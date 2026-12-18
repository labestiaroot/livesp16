#include "gui/widgets/StatusRow.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/theme/Draw.h"

#include <algorithm>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr std::string_view kChevron = "\xE2\x80\xBA";  // ›
constexpr std::string_view kEllipsis = "\xE2\x80\xA6"; // …
// A 12 lpx (glyph size) chevron with 8 lpx gaps on both sides (frame.md Breadcrumb), as the mockups place it.
constexpr float kGap = tk::space[2];
constexpr float kDspGap = tk::space[1]; // between the DSP label and its value
constexpr TextStyleId kCrumb = TextStyleId::Label; // crisp compact breadcrumb in 32 lpx StatusRow (PR-D2 D-01)

float chevronW(const TextMeasure& m)
{
    return m ? m(kCrumb, kChevron) : 5.0f;
}

float widthOf(std::span<const std::string_view> crumbs, const int* idx, int n, const TextMeasure& m)
{
    float w = 0;
    for (int i = 0; i < n; ++i)
        w += m(kCrumb, idx[i] < 0 ? kEllipsis : crumbs[static_cast<std::size_t>(idx[i])]);
    return w + static_cast<float>(n - 1) * (kGap + chevronW(m) + kGap);
}
} // namespace

RectF StatusRow::bounds() const noexcept
{
    return layout::statusRow;
}

int StatusRow::layout(std::span<const std::string_view> crumbs, const TextMeasure& m,
                      std::array<int, kMaxSegments>& out)
{
    const int n = static_cast<int>(std::min(crumbs.size(), kMaxSegments));
    for (int i = 0; i < n; ++i)
        out[static_cast<std::size_t>(i)] = i;
    if (n <= 2 || ! m || widthOf(crumbs, out.data(), n, m) <= layout::breadcrumbMaxW)
        return n;
    // HOME › … › tail segments: keep as many trailing segments as fit.
    int keep = n - 1;
    while (keep > 1)
    {
        std::array<int, kMaxSegments> t{};
        t[0] = 0;
        t[1] = -1;
        for (int k = 0; k < keep; ++k)
            t[static_cast<std::size_t>(2 + k)] = n - keep + k;
        if (keep < n - 1 && widthOf(crumbs, t.data(), keep + 2, m) <= layout::breadcrumbMaxW)
        {
            out = t;
            return keep + 2;
        }
        --keep;
    }
    out[0] = 0;
    out[1] = -1;
    out[2] = n - 1;
    return 3;
}

void StatusRow::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float cy = layout::statusCentreY;
    draw::hline(dl, 0, layout::canvasW, layout::statusH, p.border);
    std::array<int, kMaxSegments> idx{};
    const int n = layout(model_.breadcrumb, ctx.measure, idx);
    float x = layout::breadcrumbX;
    for (int i = 0; i < n; ++i)
    {
        const bool last = i == n - 1;
        const auto text = idx[static_cast<std::size_t>(i)] < 0
                              ? kEllipsis
                              : model_.breadcrumb[static_cast<std::size_t>(idx[static_cast<std::size_t>(i)])];
        dl.text(x, cy, Align::Left, kCrumb, last ? p.text1 : p.text2, text);
        if (last)
            break;
        x += (ctx.measure ? ctx.measure(kCrumb, text) : 0) + kGap;
        dl.text(x, cy, Align::Left, kCrumb, p.text3, kChevron);
        x += chevronW(ctx.measure) + kGap;
    }

    // Indicators, right to left: PLAY, REC, OUT, IN, then SYNC.
    float ix = layout::indicatorsRight;
    const double now = ctx.nowMs;
    dl.text(ix, cy, Align::Right, TextStyleId::Label, model_.playing ? p.play : p.text3, "\xE2\x96\xB6"); // ▶
    ix -= layout::indicatorPitch;
    // REC: rec while armed; pulsing 1 Hz while armed and stopped (blink-slow).
    const bool recLit = model_.recArmed && (model_.playing || theme::blinkOn(now, tk::motionBlinkSlowMs));
    dl.text(ix, cy, Align::Right, TextStyleId::Label, recLit ? p.rec : p.text3, "\xE2\x97\x8F"); // ●
    ix -= layout::indicatorPitch;
    dl.text(ix, cy, Align::Right, TextStyleId::Label,
            now - model_.midiOutAtMs < timing::midiActivityMs ? p.accent : p.text3, "OUT");
    ix -= layout::indicatorPitch;
    dl.text(ix, cy, Align::Right, TextStyleId::Label,
            now - model_.midiInAtMs < timing::midiActivityMs ? p.accent : p.text3, "IN");
    ix -= layout::indicatorPitch;
    if (! model_.syncBadge.empty())
    {
        dl.text(ix, cy, Align::Right, TextStyleId::Caption, model_.syncLost ? p.warn : p.text2, model_.syncBadge);
        ix -= layout::indicatorPitch;
    }
    // DSP / CPU: fixed-width field ending at the slot so the label does not jitter as digits change.
    const auto width = [&ctx](std::string_view s)
    { return ctx.measure ? ctx.measure(TextStyleId::Caption, s) : 8.0f * static_cast<float>(s.size()); };
    if (! model_.dsp.empty())
    {
        const bool labeled = model_.dsp.substr(0, 3) == "DSP" || model_.dsp.substr(0, 3) == "CPU";
        if (labeled)
        {
            const bool both =
                model_.dsp.find("DSP") != std::string_view::npos && model_.dsp.find("CPU") != std::string_view::npos;
            const std::string_view maxSample =
                both ? std::string_view("DSP 100% CPU 100%")
                     : (model_.dsp.substr(0, 3) == "CPU" ? std::string_view("CPU 100%") : std::string_view("DSP 100%"));
            const float field = width(maxSample);
            dl.text(ix - field, cy, Align::Left, TextStyleId::Caption, model_.dspHigh ? p.warn : p.text2, model_.dsp);
            ix -= field + tk::space[5];
        }
        else
        {
            const float field = width("100%");
            dl.text(ix - field, cy, Align::Left, TextStyleId::Caption, model_.dspHigh ? p.warn : p.text2, model_.dsp);
            dl.text(ix - field - kDspGap, cy, Align::Right, TextStyleId::Caption, p.text3, "DSP");
            ix -= field + kDspGap + width("DSP") + tk::space[5];
        }
    }
    if (model_.idleSleep)
    {
        constexpr std::string_view kSleepLabel = "SLP";
        const float w = width(kSleepLabel) + 2.0f * static_cast<float>(tk::space[2]);
        constexpr float h = 18.0f;
        const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
        dl.fill({ix - w, cy - h * 0.5f, w, h}, p.surface3, rad);
        dl.stroke({ix - w, cy - h * 0.5f, w, h}, p.border, 1.0f, rad);
        dl.text(ix - w * 0.5f, cy, Align::Centre, TextStyleId::Caption, p.text3, kSleepLabel);
        ix -= w + static_cast<float>(tk::space[3]);
    }
    // MUTE / SOLO: a filled badge, right-aligned before the indicators, the MUTE MODE detail after it.
    if (model_.padMute != UiState::PadMuteView::None)
    {
        const bool solo = model_.padMute == UiState::PadMuteView::Solo;
        const std::string_view label = solo ? "SOLO" : "MUTE";
        const auto detail = solo ? std::string_view{} : model_.muteMode;
        // In Label, so the badge reads well beside the screen's name.
        const auto labelW = [&ctx](std::string_view s)
        { return ctx.measure ? ctx.measure(TextStyleId::Label, s) : 9.0f * static_cast<float>(s.size()); };
        float right = ix;
        if (! detail.empty())
        {
            dl.text(right, cy, Align::Right, TextStyleId::Label, p.text1, detail);
            right -= labelW(detail) + static_cast<float>(tk::space[3]);
        }
        const float w = labelW(label) + 2 * static_cast<float>(tk::space[3]), h = 24;
        const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
        dl.fill({right - w, cy - h / 2, w, h}, solo ? p.warn : p.accent, rad);
        dl.text(right - w / 2, cy, Align::Centre, TextStyleId::Label, p.onAccent, label);
    }
}

bool StatusRow::dirty(double nowMs) const
{
    return (model_.recArmed && ! model_.playing) || nowMs - model_.midiInAtMs < timing::midiActivityMs + 20 ||
           nowMs - model_.midiOutAtMs < timing::midiActivityMs + 20;
}
} // namespace gui
