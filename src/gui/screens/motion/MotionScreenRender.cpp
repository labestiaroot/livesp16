// MOTION rendering (PR-B1B headroom split): MotionBody's build, lane / zoom / plot drawing, the playhead and the
// segment helper. The core lives in MotionScreen.cpp, control routing in MotionScreenInput.cpp, the shared geometry
// and class declaration in MotionScreenInternal.h.
#include "gui/screens/motion/MotionScreenInternal.h"

namespace gui::screens
{
namespace motion_detail
{
void MotionBody::build(DrawList& dl, const UiContext& ctx) const
{
    if (host_ == nullptr)
        return;
    refresh();
    const auto& p = ctx.palette;
    auto& h = *host_;
    const auto& st = h.state();
    const int t = st.selectedTrack;
    const auto colour = theme::trackColour(padColour(h, t));

    // Compact 40 lpx top toolbar: Badge | TRK/RCK/SND pills | passive BAR x/y | lane selector | actions | REC
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const float barCy = kBarY + kBarH * 0.5f;
    if (layer_ == 1)
        header_.format("R%02d MOT", st.activeScene() + 1);
    else if (layer_ == 2)
        header_.set("SND MOT");
    else
        header_.format("R%02d T%02d MOT", st.activeScene() + 1, t);
    dl.fill(kTrackBadge, colour, rad);
    dl.stroke(kTrackBadge, p.borderStrong, ctx.style.outlineWidth, rad);
    dl.text(kTrackBadge.x + kTrackBadge.w * 0.5f, barCy, Align::Centre,
            layer_ == 0 ? TextStyleId::Caption : TextStyleId::Label, p.onAccent, header_.view());

    for (int i = 0; i < kLayerCount; ++i)
    {
        const auto pill = layerPillRect(i);
        const bool active = i == layer_;
        dl.fill(pill, active ? p.accentWeak : p.surface2, rad);
        dl.stroke(pill, active ? p.accent : p.borderStrong,
                  active ? ctx.style.focusOutlineWidth : ctx.style.outlineWidth, rad);
        dl.text(pill.x + pill.w * 0.5f, barCy, Align::Centre, TextStyleId::Caption, active ? p.text1 : p.text2,
                kLayerLabels[static_cast<std::size_t>(i)]);
    }

    // Passive BAR x/y readout (responds to physical Bar1..Bar4 keys & state.sequenceFollow).
    const int bars = std::clamp((length_ + kBarSteps - 1) / kBarSteps, 1, 4);
    const int curBar = std::clamp(st.shownBar + 1, 1, bars);
    dl.fill(kBarReadout, p.surface1, rad);
    dl.stroke(kBarReadout, st.sequenceFollow ? p.accent : p.borderStrong, ctx.style.outlineWidth, rad);
    info_.format("BAR %d/%d", curBar, bars);
    dl.text(kBarReadout.x + kBarReadout.w * 0.5f, barCy, Align::Centre, TextStyleId::Label, p.text1, info_.view());

    // Compact lane selector (◀ | LANE x/y | ▶).
    const bool canNavLanes = laneCount_ > 1;
    Button::draw(dl, ctx, kLanePrev, {"\xE2\x97\x80", ButtonStyle::Plain, ! canNavLanes});
    dl.fill(kLaneInfo, p.surface2, rad);
    dl.stroke(kLaneInfo, p.borderStrong, ctx.style.outlineWidth, rad);
    if (laneCount_ > 0)
        scroll_.format("LANE %d/%d", std::max(0, selectedLane()) + 1, laneCount_);
    else
        scroll_.set("NO LANES");
    dl.text(kLaneInfo.x + kLaneInfo.w * 0.5f, barCy, Align::Centre, TextStyleId::Caption,
            laneCount_ > 0 ? p.text1 : p.text3, scroll_.view());
    Button::draw(dl, ctx, kLaneNext, {"\xE2\x96\xB6", ButtonStyle::Plain, ! canNavLanes});

    // Toolbar action buttons (ADD PARAM, CLR STEP, CLEAR, CLR ALL). Disabled on live Rack/Send layers.
    const bool trackLayer = layer_ == 0;
    for (int i = 0; i < kButtons; ++i)
    {
        const bool disabled = ! trackLayer || (i > 0 && laneCount_ == 0);
        Button::draw(dl, ctx, buttonRect(i),
                     {kButtonLabels[i], i == 3 ? ButtonStyle::Destructive : ButtonStyle::Plain, disabled, false,
                      focus_ == buttonItem(i)});
    }

    // REC toggle on right end of top toolbar (Track layer only).
    const bool rec = trackLayer && trackFlag(h, "track.motionRec", t);
    dl.fill(kRecToggle, rec ? theme::withOpacity(p.rec, 0.22f) : (trackLayer ? p.surface2 : p.surface1), rad);
    dl.stroke(kRecToggle, rec ? p.rec : (trackLayer ? p.borderStrong : p.border), ctx.style.focusOutlineWidth, rad);
    if (trackLayer && focus_ == kRecItem)
        draw::focusRing(dl, p, kRecToggle, rad);
    dl.text(kRecToggle.x + kRecToggle.w * 0.5f, barCy, Align::Centre, TextStyleId::Label,
            rec ? p.rec : (trackLayer ? p.text1 : p.text3), rec ? "\xE2\x97\x8F REC ON" : "\xE2\x97\x8F REC");

    if (const int z = zoomLane(); z >= 0)
    {
        drawZoom(dl, ctx, z, colour);
        drawPlayhead(dl, ctx, zoomPlot(), zoomPlot().y, zoomPlot().h);
        return;
    }

    // Lanes (full height below top 40 lpx toolbar).
    if (laneCount_ == 0)
    {
        const RectF emptyBox{16, kLaneY, 1248, kLaneH * kVisibleLanes - 4};
        const float cy = emptyBox.y + emptyBox.h * 0.5f;
        dl.fill(emptyBox, p.surface1, rad);
        dl.stroke(emptyBox, p.borderStrong, ctx.style.outlineWidth, rad);
        dl.text(640, cy - 20, Align::Centre, TextStyleId::Label, p.text2,
                trackLayer ? "NO MOTION ON THIS TRACK" : "RACK / SEND MOTION: TRACK LAYER ONLY");
        dl.text(640, cy + 12, Align::Centre, TextStyleId::Caption, p.text3,
                trackLayer ? "Enable REC and turn a knob while playing, or tap ADD PARAM to draw"
                           : "Switch to TRK layer to record or draw per-track motion lanes");
    }
    for (int row = 0; row < kVisibleLanes; ++row)
    {
        const int lane = top_ + row;
        if (lane >= laneCount_)
            break;
        drawLane(dl, ctx, row, lane, colour);
    }
    // Playhead across the lanes.
    if (laneCount_ > 0)
    {
        const int rows = std::min(kVisibleLanes, laneCount_ - top_);
        drawPlayhead(dl, ctx, listPlot(laneRect(0)), kLaneY, kLaneH * static_cast<float>(rows) - 4);
    }
}

void MotionBody::drawLane(DrawList& dl, const UiContext& ctx, int row, int i, std::uint32_t colour) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto r = laneRect(row);
    const auto& spec = *lane(i).spec;
    const bool selected = i == selectedLane();
    dl.fill(r, selected ? p.surface2 : p.surface1, rad);
    dl.stroke(r, selected ? p.borderStrong : p.border, selected ? ctx.style.focusOutlineWidth : ctx.style.outlineWidth,
              rad);

    // Name and the cursor step's value.
    const std::string_view laneName = ! lane(i).label.empty() ? lane(i).label : spec.label;
    dl.text(kNameX, r.y + 28, Align::Left, TextStyleId::Label, p.text1, laneName);
    const bool locked = cursorText(i, valueText_[static_cast<std::size_t>(row)], false);
    dl.text(kNameX, r.y + 56, Align::Left, TextStyleId::Caption, locked ? colour : p.text3,
            valueText_[static_cast<std::size_t>(row)].view());

    drawPlot(dl, ctx, listPlot(r), i, colour, selected, false);
    if (i == focus_)
        draw::focusRing(dl, p, r, rad);
}

void MotionBody::drawZoom(DrawList& dl, const UiContext& ctx, int i, std::uint32_t colour) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto r = kZoomRect;
    const auto& spec = *lane(i).spec;
    dl.fill(r, p.surface2, rad);
    dl.stroke(r, p.borderStrong, ctx.style.focusOutlineWidth, rad);
    const std::string_view laneName = ! lane(i).label.empty() ? lane(i).label : spec.label;
    dl.text(kNameX, r.y + 24, Align::Left, TextStyleId::Title, p.text1, laneName);
    const bool locked = cursorText(i, valueText_[0], true);
    dl.text(kNameX + 360, r.y + 24, Align::Left, TextStyleId::Label, locked ? colour : p.text2, valueText_[0].view());
    if (laneCount_ > 1)
    {
        scroll_.format("%d / %d", i + 1, laneCount_);
        dl.text(r.right() - 240, r.y + 24, Align::Right, TextStyleId::Caption, p.text3, scroll_.view());
    }
    dl.text(r.right() - 16, r.y + 24, Align::Right, TextStyleId::Caption, p.text3, "BACK: ALL PARAMETERS");

    const auto plot = zoomPlot();
    // Value scale: top, middle, bottom of the parameter's range, level with the grid lines of drawPlot.
    for (int k = 0; k < 3; ++k)
    {
        const float y01 = 1.0f - 0.5f * static_cast<float>(k);
        char buf[24];
        const int n = spec.formatValue(valueAt(spec, y01), buf, sizeof buf);
        scaleText_[static_cast<std::size_t>(k)].format("%.*s", std::max(0, n), buf);
        dl.text(plot.x - 12, plot.bottom() - y01 * plot.h, Align::Right, TextStyleId::Caption, p.text2,
                scaleText_[static_cast<std::size_t>(k)].view());
    }
    // Step numbers: every step up to one bar, else every 4th (the beats).
    const int every = length_ <= kBarSteps ? 1 : kBeatSteps;
    for (int s = 0; s < length_; s += every)
    {
        stepNumbers_[static_cast<std::size_t>(s)].format("%d", s + 1);
        dl.text(stepX(plot, s), plot.bottom() + kZoomStepsH / 2, Align::Centre, TextStyleId::Caption,
                s == cursor_ ? p.text1 : p.text3, stepNumbers_[static_cast<std::size_t>(s)].view());
    }
    drawPlot(dl, ctx, plot, i, colour, true, true);
    draw::focusRing(dl, p, r, tk::radiusS);
}

bool MotionBody::cursorText(int i, FixedText<40>& text, bool zoomed) const
{
    const auto& spec = *lane(i).spec;
    if (! lane(i).lockable)
    {
        char buf[24];
        const int n = spec.formatValue(base(i), buf, sizeof buf);
        text.format("LIVE: %.*s", std::max(0, n), buf);
        return false;
    }
    float v = 0;
    const bool locked = lockAt(i, cursor_, v);
    char buf[24];
    const int n = spec.formatValue(locked ? v : base(i), buf, sizeof buf);
    if (zoomed)
        text.format("STEP %d: %.*s", cursor_ + 1, std::max(0, n), buf);
    else
        text.format("%d: %.*s", cursor_ + 1, std::max(0, n), buf);
    return locked;
}

void MotionBody::drawPlot(DrawList& dl, const UiContext& ctx, const RectF& plot, int i, std::uint32_t colour,
                          bool cursor, bool zoom) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto& spec = *lane(i).spec;
    dl.fill(plot, p.bg, rad);
    dl.stroke(plot, p.border, 1.0f, rad);
    const float x0 = plot.x + kPlotPad, w = plot.w - 2 * kPlotPad;
    const float stepW = w / static_cast<float>(length_);
    if (zoom)
    {
        for (int g = 1; g < 4; ++g)
            draw::hline(dl, plot.x, plot.right(), plot.y + plot.h * static_cast<float>(g) / 4, p.border);
        for (int b = kBeatSteps; b < length_; b += kBeatSteps)
            if (b % kBarSteps != 0)
                draw::vline(dl, x0 + stepW * static_cast<float>(b), plot.y, plot.bottom(), p.border);
    }
    for (int b = kBarSteps; b < length_; b += kBarSteps)
        draw::vline(dl, x0 + stepW * static_cast<float>(b), plot.y, plot.bottom(), p.borderStrong);
    if (cursor)
        dl.fill({x0 + stepW * static_cast<float>(cursor_), plot.y, std::max(2.0f, stepW), plot.h},
                theme::withOpacity(p.accent, 0.18f));
    auto yOf = [&](float value) { return plot.bottom() - spec.normalised(value) * plot.h; };
    const float baseY = yOf(base(i));
    dl.fill({x0, baseY - 0.5f, w, 1}, theme::withOpacity(p.text3, 0.6f));

    // The value each step plays, joined by straight lines (columns of 2 lpx where the line slopes).
    std::array<float, kSteps> ys{};
    std::array<bool, kSteps> lk{};
    for (int s = 0; s < length_; ++s)
    {
        float lv = 0;
        lk[static_cast<std::size_t>(s)] = lockAt(i, s, lv);
        ys[static_cast<std::size_t>(s)] = lk[static_cast<std::size_t>(s)] ? yOf(lv) : baseY;
    }
    const auto dim = theme::withOpacity(p.text3, 0.8f);
    const float thick = zoom ? 3.0f : 2.0f, dot = zoom ? 14.0f : 8.0f;
    for (int s = 0; s + 1 < length_; ++s)
    {
        const bool both = lk[static_cast<std::size_t>(s)] && lk[static_cast<std::size_t>(s + 1)];
        const bool any = lk[static_cast<std::size_t>(s)] || lk[static_cast<std::size_t>(s + 1)];
        if (! any)
            continue; // the track's own value: already the base line
        segment(dl, stepX(plot, s), ys[static_cast<std::size_t>(s)], stepX(plot, s + 1),
                ys[static_cast<std::size_t>(s + 1)], both ? colour : dim, thick);
    }
    for (int s = 0; s < length_; ++s)
        if (lk[static_cast<std::size_t>(s)])
        {
            const float x = stepX(plot, s), y = ys[static_cast<std::size_t>(s)];
            dl.fill({x - dot / 2, y - dot / 2, dot, dot}, colour, dot / 2);
        }
}

void MotionBody::drawPlayhead(DrawList& dl, const UiContext& ctx, const RectF& plot, float y0, float h) const
{
    const auto* v = view();
    if (host_->state().playing && v != nullptr && v->playStep > 0 && v->playStep <= length_)
        dl.fill({stepX(plot, v->playStep - 1) - 1, y0, 2, h}, theme::withOpacity(ctx.palette.playhead, 0.7f));
}

void MotionBody::segment(DrawList& dl, float xa, float ya, float xb, float yb, std::uint32_t c, float t)
{
    const float dx = xb - xa, dy = yb - ya;
    if (std::fabs(dy) < 1.0f)
    {
        dl.fill({xa, std::min(ya, yb) - t / 2, dx, t}, c);
        return;
    }
    const int n = std::clamp(static_cast<int>(std::fabs(dy) / 2.0f) + 1, 1, std::max(1, static_cast<int>(dx / 2.0f)));
    const float cw = dx / static_cast<float>(n);
    for (int k = 0; k < n; ++k)
    {
        const float y0 = ya + dy * static_cast<float>(k) / static_cast<float>(n);
        const float y1 = ya + dy * static_cast<float>(k + 1) / static_cast<float>(n);
        dl.fill({xa + cw * static_cast<float>(k), std::min(y0, y1) - t / 2, cw + 0.5f, std::fabs(y1 - y0) + t}, c);
    }
}
} // namespace motion_detail
} // namespace gui::screens
