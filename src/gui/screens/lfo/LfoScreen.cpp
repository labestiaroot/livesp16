// LFO (PR-B3D 2-panel redesign on 1280x768 logical canvas / 4 lpx grid):
//   - Rail (x=104..264): DESTINATION, SHAPE, SETTING, SYNC.
//   - Left Panel ({280, 188, 432, 464}): live animated LfoGraph ({280, 188, 432, 344}) + parameter summary card
//     ({280, 540, 432, 112}) showing Shape, Speed/Sync division, Sync, Trigger Mode, Phase, and Bypass status.
//   - Right Panel ({724, 188, 452, 464}): MOD MATRIX header + Touch-to-Learn [+ MAP] toggle button + 4 interactive
//     bipolar target rows (T1..T4), each with slot badge, auto-discover destination picker button, quick clear [x],
//     interactive bipolar horizontal depth bar (-100%..+100%), and numeric depth readout.
#include "gui/screens/lfo/LfoScreenInternal.h"

namespace gui::screens
{
namespace lfo_detail
{
void LfoBody::build(DrawList& dl, const UiContext& ctx) const
{
    if (host_ == nullptr)
        return;
    if (! focusSet_)
    {
        focusSet_ = true;
        if (ctx.focus.focused < 0)
            ctx.focus.focused = kRailDestination;
    }
    update(ctx.nowMs);
    graph_.build(dl, ctx);
    drawSummary(dl, ctx);
    drawMatrix(dl, ctx);
}

void LfoBody::railState(int index, const RailItemSpec&, RailItemState& st) const
{
    if (host_ != nullptr && index == kRailDestination)
        st.value = destinationName();
}

bool LfoBody::railRect(int index, const RailItemSpec&, RectF& rect) const
{
    rect = modalRailItem(index);
    return true;
}

bool LfoBody::railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                       const UiContext& ctx) const
{
    const auto r = modalRailItem(index);
    if (index == kRailDestination && stale())
    {
        OptionSelector::draw(dl, ctx, r, {item.label, {}, st.disabled, st.pressed, st.focused});
        const auto& p = ctx.palette;
        dl.text(r.x + tk::space[4], r.y + r.h - 28, Align::Left, TextStyleId::BodyStrong, p.text3, st.value);
        glyph::draw(dl, glyph::Kind::Caution, r.x + r.w - 40, r.y + r.h - 38, 20, p.warn);
        return true;
    }
    switch (item.kind)
    {
    case RailItemSpec::Kind::Option:
        OptionSelector::draw(dl, ctx, r, {item.label, st.value, st.disabled, st.pressed, st.focused});
        break;
    case RailItemSpec::Kind::Toggle:
        Toggle::draw(dl, ctx, r, {item.label, st.on, st.disabled, st.pressed, st.focused, st.onColour});
        break;
    case RailItemSpec::Kind::Button:
        Button::draw(dl, ctx, r, {item.label, ButtonStyle::Plain, st.disabled, st.pressed, st.focused});
        break;
    }
    return true;
}

const ColumnSpec* LfoBody::stripSpec(std::string_view key) const
{
    return key == "lfo.destination" ? &kDestinationColumn : nullptr;
}

void LfoBody::stripColumn(int column, ParamColumnModel& c) const
{
    if (host_ == nullptr || c.spec == nullptr)
        return;
    if (column == kColSpeed && sync())
        c.valueText =
            lfo::divisions(syncTable())[static_cast<std::size_t>(lfo::syncDivisionIndex(c.value, syncTable()))].label;
    else if (column == kColDestination)
    {
        const auto* v = targets();
        c.value = v != nullptr && v->current >= 0 && v->current < static_cast<int>(v->targets.size())
                      ? static_cast<float>(v->targets[static_cast<std::size_t>(v->current)].id)
                      : -1.0f;
        c.valueText = destinationName();
        c.stepped = true;
        c.inactive = stale();
    }
}

bool LfoBody::hasAnyDestination() const
{
    const auto* v = targets();
    if (v == nullptr)
        return false;
    for (const auto& row : v->slots)
        if (row.active)
            return true;
    return ! v->none;
}

std::string_view LfoBody::destinationName() const
{
    const auto* v = targets();
    return v == nullptr || v->name.empty() ? std::string_view("NONE") : v->name;
}

bool LfoBody::stale() const
{
    const auto* v = targets();
    return v != nullptr && v->stale;
}

void LfoBody::drawSummary(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(kLeftSummary, p.surface1, rad);
    dl.stroke(kLeftSummary, p.borderStrong, ctx.style.outlineWidth, rad);

    const int shape = std::clamp(static_cast<int>(std::lround(param("lfo.shape", 0))), 0, 7);
    const float speed = param("lfo.speed", 21);
    const bool syncOn = sync();
    const int mode = std::clamp(static_cast<int>(std::lround(param("lfo.triggerMode", 1))), 0, 2);
    const int phaseDeg = static_cast<int>(std::lround(lfo::phase01(param("lfo.phase", 0)) * 360.0f));
    const bool bypassed = param("lfo.bypass", 0) >= 0.5f;

    char speedBuf[24];
    std::string_view speedTxt;
    if (syncOn)
    {
        speedTxt =
            lfo::divisions(syncTable())[static_cast<std::size_t>(lfo::syncDivisionIndex(speed, syncTable()))].label;
    }
    else
    {
        std::snprintf(speedBuf, sizeof speedBuf, "%.2f Hz", static_cast<double>(lfo::speedHz(speed)));
        speedTxt = speedBuf;
    }
    char phaseBuf[24];
    std::snprintf(phaseBuf, sizeof phaseBuf, "%d\xC2\xB0", phaseDeg);

    const float x0 = kLeftSummary.x + 16.0f;
    const float x1 = kLeftSummary.x + 156.0f;
    const float x2 = kLeftSummary.x + 300.0f;
    const float yCap0 = kLeftSummary.y + 18.0f;
    const float yVal0 = kLeftSummary.y + 40.0f;
    const float yCap1 = kLeftSummary.y + 70.0f;
    const float yVal1 = kLeftSummary.y + 92.0f;

    dl.text(x0, yCap0, Align::Left, TextStyleId::Caption, p.text3, "SHAPE");
    dl.text(x0, yVal0, Align::Left, TextStyleId::BodyStrong, p.text1, kShapeLabels[static_cast<std::size_t>(shape)]);
    dl.text(x1, yCap0, Align::Left, TextStyleId::Caption, p.text3, "SPEED");
    dl.text(x1, yVal0, Align::Left, TextStyleId::BodyStrong, p.text1, speedTxt);
    dl.text(x2, yCap0, Align::Left, TextStyleId::Caption, p.text3, "SYNC");
    dl.text(x2, yVal0, Align::Left, TextStyleId::BodyStrong, syncOn ? p.accent : p.text2, syncOn ? "ON" : "OFF");

    dl.text(x0, yCap1, Align::Left, TextStyleId::Caption, p.text3, "MODE");
    dl.text(x0, yVal1, Align::Left, TextStyleId::BodyStrong, p.text1, kModeLabels[static_cast<std::size_t>(mode)]);
    dl.text(x1, yCap1, Align::Left, TextStyleId::Caption, p.text3, "PHASE");
    dl.text(x1, yVal1, Align::Left, TextStyleId::BodyStrong, p.text1, phaseBuf);
    dl.text(x2, yCap1, Align::Left, TextStyleId::Caption, p.text3, "STATUS");
    dl.text(x2, yVal1, Align::Left, TextStyleId::BodyStrong, bypassed ? p.warn : p.play,
            bypassed ? "BYPASS" : "ACTIVE");
}

void LfoBody::drawMatrix(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto* v = targets();
    const bool learnActive = v != nullptr && v->learnActive;
    const auto trackCol = theme::trackColour(padColour(*host_, host_->state().selectedTrack));
    const int r1 = std::clamp(host_->state().activeScene(), 0, base::kRacks - 1) + 1;
    const int t1 = host_->state().selectedTrack;

    if (learnActive)
    {
        dl.text(kRightHeader.x, kRightHeader.y + 14.0f, Align::Left, TextStyleId::Caption, p.warn,
                "LEARN: TURN KNOB / SELECT PARAM");
        char banner[48];
        std::snprintf(banner, sizeof banner, "R%02d T%02d \xC2\xB7 ARMED ON T%d", r1, t1,
                      std::clamp(v->learnSlot, 0, kLfoTargetSlots - 1) + 1);
        dl.text(kRightHeader.x, kRightHeader.y + 34.0f, Align::Left, TextStyleId::Label, p.text1, banner);
    }
    else
    {
        char hdr[32];
        std::snprintf(hdr, sizeof hdr, "MOD MATRIX \xC2\xB7 R%02d T%02d", r1, t1);
        dl.text(kRightHeader.x, kRightHeader.y + 22.0f, Align::Left, TextStyleId::Label, p.text1, hdr);
    }
    dl.fill(kLearnBtn, learnActive ? p.warn : p.surface2, rad);
    dl.stroke(kLearnBtn, learnActive ? p.warn : p.accent, learnActive ? 2.0f : 1.0f, rad);
    dl.text(kLearnBtn.x + kLearnBtn.w * 0.5f, kLearnBtn.y + kLearnBtn.h * 0.5f, Align::Centre, TextStyleId::BodyStrong,
            learnActive ? p.onAccent : p.text1, learnActive ? "CANCEL" : "+ MAP");

    for (int s = 0; s < kLfoTargetSlots; ++s)
    {
        const auto si = static_cast<std::size_t>(s);
        const LfoTargetRow row = v != nullptr ? v->slots[si] : LfoTargetRow{};
        const bool selected = s == selectedSlot_;

        const auto badge = slotBadgeRect(s);
        const std::uint32_t badgeBg = row.learnArmed ? p.warn : (selected ? p.accentWeak : p.surface2);
        const std::uint32_t badgeBorder = row.learnArmed ? p.warn : (selected ? p.accent : p.borderStrong);
        dl.fill(badge, badgeBg, rad);
        dl.stroke(badge, badgeBorder, (row.learnArmed || selected) ? 2.0f : 1.0f, rad);
        dl.text(badge.x + badge.w * 0.5f, badge.y + badge.h * 0.5f, Align::Centre, TextStyleId::BodyStrong,
                row.learnArmed ? p.onAccent : p.text1, kSlotBadges[si]);

        const auto dest = slotDestRect(s);
        dl.fill(dest, row.active ? p.surface2 : p.surface1, rad);
        dl.stroke(dest, row.learnArmed ? p.warn : (row.active ? p.borderStrong : p.border), 1.0f, rad);
        const std::string_view label = row.active ? row.label : std::string_view("+ ASSIGN");
        const std::uint32_t labelCol = ! row.active ? p.text3 : (row.stale ? p.text3 : p.text1);
        dl.text(dest.x + 12.0f, dest.y + dest.h * 0.5f, Align::Left,
                row.active ? TextStyleId::BodyStrong : TextStyleId::Body, labelCol, label);
        if (row.stale)
            glyph::draw(dl, glyph::Kind::Caution, dest.right() - 32.0f, dest.y + 12.0f, 20.0f, p.warn);

        const auto clr = slotClearRect(s);
        dl.fill(clr, row.active ? p.surface2 : p.surface1, rad);
        dl.stroke(clr, row.active ? p.borderStrong : p.border, 1.0f, rad);
        dl.text(clr.x + clr.w * 0.5f, clr.y + clr.h * 0.5f, Align::Centre, TextStyleId::BodyStrong,
                row.active ? p.text1 : p.text3, "\xC3\x97");

        const auto bar = slotDepthBarRect(s);
        dl.fill(bar, p.surface1, rad);
        dl.stroke(bar, row.active ? p.borderStrong : p.border, 1.0f, rad);
        const float midX = bar.x + bar.w * 0.5f;
        draw::vline(dl, midX, bar.y + 4.0f, bar.bottom() - 4.0f, p.borderStrong);
        if (row.active && row.depth != 0)
        {
            const float frac = static_cast<float>(std::clamp(row.depth, -100, 100)) / 100.0f;
            const float halfW = (bar.w - 8.0f) * 0.5f;
            const float fillW = std::fabs(frac) * halfW;
            const float fillX = frac >= 0.0f ? midX : (midX - fillW);
            dl.fill({fillX, bar.y + 6.0f, fillW, bar.h - 12.0f}, trackCol, 1.0f);
        }

        const auto val = slotDepthValRect(s);
        dl.fill(val, p.surface1, rad);
        dl.stroke(val, row.active ? p.borderStrong : p.border, 1.0f, rad);
        char depthBuf[24];
        if (! row.active)
            std::snprintf(depthBuf, sizeof depthBuf, "\xE2\x80\x94");
        else if (row.depth > 0)
            std::snprintf(depthBuf, sizeof depthBuf, "+%d%%", row.depth);
        else
            std::snprintf(depthBuf, sizeof depthBuf, "%d%%", row.depth);
        dl.text(val.x + val.w * 0.5f, val.y + val.h * 0.5f, Align::Centre, TextStyleId::Caption,
                row.active ? p.text1 : p.text3, depthBuf);
    }
}

LfoView LfoBody::viewOf(float speed, float depth, float phase, int shape, bool syncOn, int randomStart, int mode,
                        lfo::SyncTable table)
{
    LfoView v;
    v.shape = shape;
    v.depth01 = lfo::depth01(depth);
    v.phase01 = lfo::phase01(phase);
    v.cycles =
        syncOn ? static_cast<float>(static_cast<double>(LfoGraph::kWindowQuarters) / lfo::syncQuarters(speed, table))
               : lfo::speedHz(speed) * LfoGraph::kWindowSeconds;
    v.seed = lfo::seedOf(randomStart);
    v.oneShot = mode == kModeOneShot;
    return v;
}

void LfoBody::update(double nowMs) const
{
    auto& h = *host_;
    const auto& st = h.state();
    const int scope = static_cast<int>(st.trackScope());
    if (scope != lastScope_)
    {
        lastScope_ = scope;
        lastHit_ = -1e9;
        anchorMs_ = nowMs;
    }
    const int t = st.selectedTrack;
    const float speed = param("lfo.speed", 21), depth = param("lfo.depth", 63), phase = param("lfo.phase", 0);
    const int shape = static_cast<int>(std::lround(param("lfo.shape", 0)));
    const int mode = static_cast<int>(std::lround(param("lfo.triggerMode", 1)));
    const int random = static_cast<int>(std::lround(param("lfo.randomSeeds", 0)));
    const bool syncOn = sync();
    const auto base = viewOf(speed, depth, phase, shape, syncOn, random, mode, syncTable());
    graph_.setShape(base.shape, base.depth01, base.phase01, syncOn, bpm(), base.cycles, base.seed, base.oneShot);
    graph_.setStyle(theme::trackColour(padColour(h, t)), static_cast<int>(std::lround(depth)), ! hasAnyDestination(),
                    param("lfo.bypass", 0) >= 0.5f);
    bool locked = false;
    float lv[3] = {speed, depth, phase};
    if (st.stepHeld > 0)
    {
        static constexpr std::string_view keys[3] = {"lfo.speed", "lfo.depth", "lfo.phase"};
        for (int k = 0; k < 3; ++k)
            locked |= h.values().lockOf(keys[k], st.trackScope(), st.heldPatternStep(), lv[k]);
    }
    if (locked)
    {
        const auto v = viewOf(lv[0], lv[1], lv[2], shape, syncOn, random, mode, syncTable());
        graph_.setLocked(&v);
    }
    else
        graph_.setLocked(nullptr);
    live(nowMs, base, syncOn, speed, mode);
}

void LfoBody::live(double nowMs, const LfoView& v, bool syncOn, float speed, int mode) const
{
    const auto& st = host_->state();
    const bool playing = st.playing;
    if (playing && ! wasPlaying_)
        anchorMs_ = nowMs;
    wasPlaying_ = playing;
    const double hit = host_->feeds().lastHitMs(st.selectedTrack);
    if (mode != kModeFree && hit != lastHit_ && hit > anchorMs_ && hit <= nowMs)
        anchorMs_ = hit;
    lastHit_ = hit;
    if (! playing || v.cycles <= 0)
    {
        graph_.setLive(0, 0, false);
        return;
    }
    const double quarters = lfo::syncQuarters(speed, syncTable());
    double e = syncOn ? (nowMs - anchorMs_) / 60000.0 * bpm() / quarters
                      : static_cast<double>(lfo::speedHz(speed)) * (nowMs - anchorMs_) / 1000.0;
    e = std::max(0.0, e);
    if (v.oneShot)
        e = std::min(e, 1.0);
    const double inWindow = std::fmod(e, static_cast<double>(v.cycles));
    graph_.setLive(static_cast<float>(inWindow / static_cast<double>(v.cycles)),
                   LfoGraph::shapeValue(v.shape, static_cast<double>(v.phase01) + e, v.seed), true);
}
} // namespace lfo_detail

namespace
{
std::unique_ptr<Widget> makeLfoGraph(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<lfo_detail::LfoBody>(a);
}

constexpr RailItemSpec kLfoRail[] = {{RailItemSpec::Kind::Option, "DESTINATION", {}, "lfo.destination"},
                                     {RailItemSpec::Kind::Option, "SHAPE", {}, "lfo.shape"},
                                     {RailItemSpec::Kind::Button, "SETTING"},
                                     {RailItemSpec::Kind::Toggle, "SYNC", {}, "lfo.sync"}};
} // namespace

void registerLfo(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("LfoGraph", &makeLfoGraph);
    screens.add(
        ScreenSpec{.id = "track.lfo",
                   .title = "LFO",
                   .parent = "track.menu",
                   .body = BodyTemplate::RailContent,
                   .contextBar = ContextBarKind::TrackContext,
                   .rail = kLfoRail,
                   .bodyComponent = "LfoGraph",
                   .strip = {"LFO", {"lfo.speed", "lfo.depth", "lfo.phase", "lfo.destination", "lfo.shape", ""}},
                   .modal = true});
}
} // namespace gui::screens
