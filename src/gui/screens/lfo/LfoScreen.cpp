// LFO (PR-B3D 2-panel redesign on 1280x768 logical canvas / 4 lpx grid):
//   - Rail (x=104..264): DESTINATION, SHAPE, SETTING, SYNC.
//   - Left Panel ({280, 188, 432, 464}): live animated LfoGraph ({280, 188, 432, 344}) + parameter summary card
//     ({280, 540, 432, 112}) showing Shape, Speed/Sync division, Sync, Trigger Mode, Phase, and Bypass status.
//   - Right Panel ({724, 188, 452, 464}): MOD MATRIX header + Touch-to-Learn [+ MAP] toggle button + 4 interactive
//     bipolar target rows (T1..T4), each with slot badge, auto-discover destination picker button, quick clear [x],
//     interactive bipolar horizontal depth bar (-100%..+100%), and numeric depth readout.
#include "gui/screens/lfo/LfoView.h"

#include "gui/core/CommandIds.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/LfoGraph.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/Toggle.h"

#include "params/Display.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace lfo = ::params::display::lfo;
constexpr int kRailDestination = 0, kRailShape = 1, kRailSetting = 2;
constexpr int kColSpeed = 0, kColDestination = 3;
constexpr int kModeFree = 0, kModeOneShot = 2;

// PR-D2 D-12/D-13 + PR-B3D 2-panel modal geometry (strict 4 lpx grid, tap targets >= 44 lpx).
constexpr RectF kModalInner{104, 188, 1072, 464};
constexpr RectF kLeftGraph{280, 188, 432, 344};
constexpr RectF kLeftSummary{280, 540, 432, 112};
constexpr RectF kRightHeader{724, 188, 452, 48};
constexpr RectF kLearnBtn{1028, 188, 148, 44};

constexpr RectF modalRailItem(int index) noexcept
{
    return {104.0f, 188.0f + 120.0f * static_cast<float>(index), 160.0f, 104.0f};
}
constexpr RectF slotRowRect(int slot) noexcept
{
    return {724.0f, 244.0f + 104.0f * static_cast<float>(slot), 452.0f, 96.0f};
}
constexpr RectF slotBadgeRect(int slot) noexcept
{
    return {724.0f, 244.0f + 104.0f * static_cast<float>(slot), 44.0f, 44.0f};
}
constexpr RectF slotDestRect(int slot) noexcept
{
    return {772.0f, 244.0f + 104.0f * static_cast<float>(slot), 356.0f, 44.0f};
}
constexpr RectF slotClearRect(int slot) noexcept
{
    return {1132.0f, 244.0f + 104.0f * static_cast<float>(slot), 44.0f, 44.0f};
}
constexpr RectF slotDepthBarRect(int slot) noexcept
{
    return {724.0f, 292.0f + 104.0f * static_cast<float>(slot), 376.0f, 44.0f};
}
constexpr RectF slotDepthValRect(int slot) noexcept
{
    return {1104.0f, 292.0f + 104.0f * static_cast<float>(slot), 72.0f, 44.0f};
}

static_assert(L::onGrid(kModalInner) && L::onGrid(kLeftGraph) && L::onGrid(kLeftSummary) && L::onGrid(kRightHeader) &&
              L::onGrid(kLearnBtn) && L::onGrid(modalRailItem(0)) && L::onGrid(modalRailItem(3)));
static_assert(L::onGrid(slotRowRect(0)) && L::onGrid(slotRowRect(3)) && L::onGrid(slotBadgeRect(0)) &&
              L::onGrid(slotDestRect(0)) && L::onGrid(slotClearRect(0)) && L::onGrid(slotDepthBarRect(0)) &&
              L::onGrid(slotDepthValRect(0)));
static_assert(L::inside(kModalInner, slotRowRect(3)) && L::inside(kModalInner, slotClearRect(0)) &&
              L::inside(kModalInner, slotDepthValRect(0)));

constexpr std::array<std::string_view, kLfoTargetSlots> kSlotBadges{"T1", "T2", "T3", "T4"};
constexpr std::array<std::string_view, kLfoTargetSlots> kSlotPopupTitles{"LFO T1 TARGET", "LFO T2 TARGET",
                                                                         "LFO T3 TARGET", "LFO T4 TARGET"};
constexpr std::array<std::string_view, 8> kShapeLabels{"SINE",   "TRIANGLE", "SAW UP",    "SAW",
                                                       "SQUARE", "RANDOM",   "PULSE 25%", "PULSE 12%"};
constexpr std::array<std::string_view, 3> kModeLabels{"FREE", "TRIGGER", "ONE SHOT"};

int formatDestination(const void*, float v, char* buf, int n) noexcept
{
    if (v < 0.0f)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "NONE");
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(v + 0.5f));
}

const ColumnSpec kDestinationColumn = []
{
    ColumnSpec c;
    c.label = "DESTINATION";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1;
    c.maxValue = 2047;
    c.format = &formatDestination;
    return c;
}();

class LfoBody final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    explicit LfoBody(const BodyArgs& a) noexcept : host_(a.host) { graph_.setBounds(kLeftGraph); }
    RectF bounds() const noexcept override { return kModalInner; }

    void build(DrawList& dl, const UiContext& ctx) const override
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

    bool dirty(double) const override { return graph_.liveOn(); }

    bool mayLeave(std::string_view) override
    {
        if (host_ != nullptr)
        {
            if (const auto* v = targets(); v != nullptr && v->learnActive)
            {
                const int t = host_->state().selectedTrack;
                host_->command({cmd::kLfoToggleLearn, t - 1, v->learnSlot >= 0 ? v->learnSlot : 0, 0});
            }
        }
        dragDepthSlot_ = -1;
        return true;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e))
            return false;
        const float x = touch::x(e);
        const float y = touch::y(e);
        const int t0 = (host_->state().selectedTrack - 1) & (base::kTracks - 1);

        if (e.value == touch::kUp)
        {
            if (dragDepthSlot_ >= 0)
            {
                dragDepthSlot_ = -1;
                return true;
            }
            return false;
        }
        if (e.value == touch::kDrag)
        {
            if (dragDepthSlot_ < 0)
                return false;
            emitDepthAt(t0, dragDepthSlot_, x);
            return true;
        }
        // touch::kDown
        if (contains(kLearnBtn, x, y))
        {
            host_->command({cmd::kLfoToggleLearn, t0, selectedSlot_, -1});
            return true;
        }
        const auto* v = targets();
        for (int s = 0; s < kLfoTargetSlots; ++s)
        {
            const bool active = v != nullptr && v->slots[static_cast<std::size_t>(s)].active;
            if (contains(slotBadgeRect(s), x, y))
            {
                selectedSlot_ = s;
                if (v != nullptr && v->learnActive && v->learnSlot != s)
                    host_->command({cmd::kLfoToggleLearn, t0, s, 1});
                return true;
            }
            if (contains(slotDestRect(s), x, y))
            {
                selectedSlot_ = s;
                openSlotPicker(t0, s);
                return true;
            }
            if (contains(slotClearRect(s), x, y))
            {
                if (active)
                    host_->command({cmd::kLfoClearTarget, t0, s, 0});
                return true;
            }
            if (contains(slotDepthBarRect(s), x, y))
            {
                selectedSlot_ = s;
                if (active)
                {
                    dragDepthSlot_ = s;
                    emitDepthAt(t0, s, x);
                }
                return true;
            }
        }
        return false;
    }

    // --- rail ---
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ != nullptr && index == kRailDestination)
            st.value = destinationName();
    }
    bool railRect(int index, const RailItemSpec&, RectF& rect) const override
    {
        rect = modalRailItem(index);
        return true;
    }
    bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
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
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        switch (index)
        {
        case kRailDestination:
            host_->open("lfo.destination");
            return true;
        case kRailShape:
            host_->open("lfo.shape");
            return true;
        case kRailSetting:
            host_->open("lfo.setting");
            return true;
        default:
            return false;
        }
    }

    // --- strip ---
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        return key == "lfo.destination" ? &kDestinationColumn : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (host_ == nullptr || c.spec == nullptr)
            return;
        if (column == kColSpeed && sync())
            c.valueText =
                lfo::divisions(syncTable())[static_cast<std::size_t>(lfo::syncDivisionIndex(c.value, syncTable()))]
                    .label;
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
    bool stripTurn(int column, const ColumnSpec&, int detents, bool) override
    {
        if (host_ == nullptr || host_->state().stepHeld > 0)
            return false;
        const int t = host_->state().selectedTrack;
        if (column == kColSpeed && sync())
        {
            const auto n = static_cast<int>(lfo::divisions(syncTable()).size());
            const int i = lfo::syncDivisionIndex(param("lfo.speed", 21), syncTable());
            setTrackParam(*host_, "lfo.speed", t,
                          lfo::syncDivisionKnob(std::clamp(i + detents, 0, n - 1), syncTable()));
            return true;
        }
        if (column == kColDestination)
        {
            const auto* v = targets();
            if (v == nullptr || v->targets.empty())
                return true;
            const int next = std::clamp(v->current + detents, 0, static_cast<int>(v->targets.size()) - 1);
            host_->command({cmd::kLfoSetTarget, t - 1, 0, next});
            return true;
        }
        return false;
    }

private:
    const LfoTargetsView* targets() const { return host_->viewAs<LfoTargetsView>("lfo.targets"); }
    float param(std::string_view key, float fallback) const
    {
        return trackParam(*host_, key, host_->state().selectedTrack, fallback);
    }
    bool sync() const { return param("lfo.sync", 0) >= 0.5f; }
    lfo::SyncTable syncTable() const
    {
        return param("lfo.syncTable", 0) >= 0.5f ? lfo::SyncTable::Musical : lfo::SyncTable::Steps;
    }
    bool hasAnyDestination() const
    {
        const auto* v = targets();
        if (v == nullptr)
            return false;
        for (const auto& row : v->slots)
            if (row.active)
                return true;
        return ! v->none;
    }
    std::string_view destinationName() const
    {
        const auto* v = targets();
        return v == nullptr || v->name.empty() ? std::string_view("NONE") : v->name;
    }
    bool stale() const
    {
        const auto* v = targets();
        return v != nullptr && v->stale;
    }
    double bpm() const { return std::max(20.0, std::strtod(host_->state().bpm.text, nullptr)); }

    void emitDepthAt(int track0, int slot, float x)
    {
        const auto bar = slotDepthBarRect(slot);
        const float norm = std::clamp((x - bar.x) / bar.w, 0.0f, 1.0f);
        const int depth = std::clamp(static_cast<int>(std::lround((norm * 2.0f - 1.0f) * 100.0f)), -100, 100);
        host_->command({cmd::kLfoSetTargetDepth, track0, slot, depth});
    }

    void openSlotPicker(int track0, int slot)
    {
        const auto* v = targets();
        if (v == nullptr || v->targets.empty())
            return;
        ListRequest req;
        req.title = kSlotPopupTitles[static_cast<std::size_t>(std::clamp(slot, 0, kLfoTargetSlots - 1))];
        req.grouped = true;
        req.items.reserve(v->targets.size());
        for (std::size_t i = 0; i < v->targets.size(); ++i)
        {
            const auto& tgt = v->targets[i];
            req.items.push_back({tgt.name, tgt.group, {}, static_cast<int>(i)});
        }
        const auto& row = v->slots[static_cast<std::size_t>(slot)];
        req.current = row.active ? row.targetIndex : 0;
        ScreenHost* host = host_;
        req.onChoose = [host, track0, slot](int, const ListItem& it)
        { host->command({cmd::kLfoSetTarget, track0, slot, it.value}); };
        if (host_->showPopup(std::make_unique<ListPopup>(std::move(req))) == nullptr && slot == 0)
            host_->open("lfo.destination");
    }

    void drawSummary(DrawList& dl, const UiContext& ctx) const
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
        dl.text(x0, yVal0, Align::Left, TextStyleId::BodyStrong, p.text1,
                kShapeLabels[static_cast<std::size_t>(shape)]);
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

    void drawMatrix(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const auto* v = targets();
        const bool learnActive = v != nullptr && v->learnActive;
        const auto trackCol = theme::trackColour(padColour(*host_, host_->state().selectedTrack));

        // Right-panel header + Touch-to-Learn [+ MAP] button.
        if (learnActive)
        {
            dl.text(kRightHeader.x, kRightHeader.y + 14.0f, Align::Left, TextStyleId::Caption, p.warn,
                    "LEARN: TURN KNOB / SELECT PARAM");
            char banner[32];
            std::snprintf(banner, sizeof banner, "ARMED ON T%d", std::clamp(v->learnSlot, 0, kLfoTargetSlots - 1) + 1);
            dl.text(kRightHeader.x, kRightHeader.y + 34.0f, Align::Left, TextStyleId::Label, p.text1, banner);
        }
        else
        {
            dl.text(kRightHeader.x, kRightHeader.y + 22.0f, Align::Left, TextStyleId::Label, p.text1, "MOD MATRIX");
        }
        dl.fill(kLearnBtn, learnActive ? p.warn : p.surface2, rad);
        dl.stroke(kLearnBtn, learnActive ? p.warn : p.accent, learnActive ? 2.0f : 1.0f, rad);
        dl.text(kLearnBtn.x + kLearnBtn.w * 0.5f, kLearnBtn.y + kLearnBtn.h * 0.5f, Align::Centre,
                TextStyleId::BodyStrong, learnActive ? p.onAccent : p.text1, learnActive ? "CANCEL" : "+ MAP");

        // 4 Target Rows (T1..T4).
        for (int s = 0; s < kLfoTargetSlots; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            const LfoTargetRow row = v != nullptr ? v->slots[si] : LfoTargetRow{};
            const bool selected = s == selectedSlot_;

            // Slot badge (T1..T4).
            const auto badge = slotBadgeRect(s);
            const std::uint32_t badgeBg = row.learnArmed ? p.warn : (selected ? p.accentWeak : p.surface2);
            const std::uint32_t badgeBorder = row.learnArmed ? p.warn : (selected ? p.accent : p.borderStrong);
            dl.fill(badge, badgeBg, rad);
            dl.stroke(badge, badgeBorder, (row.learnArmed || selected) ? 2.0f : 1.0f, rad);
            dl.text(badge.x + badge.w * 0.5f, badge.y + badge.h * 0.5f, Align::Centre, TextStyleId::BodyStrong,
                    row.learnArmed ? p.onAccent : p.text1, kSlotBadges[si]);

            // Destination picker button.
            const auto dest = slotDestRect(s);
            dl.fill(dest, row.active ? p.surface2 : p.surface1, rad);
            dl.stroke(dest, row.learnArmed ? p.warn : (row.active ? p.borderStrong : p.border), 1.0f, rad);
            const std::string_view label = row.active ? row.label : std::string_view("+ ASSIGN");
            const std::uint32_t labelCol = ! row.active ? p.text3 : (row.stale ? p.text3 : p.text1);
            dl.text(dest.x + 12.0f, dest.y + dest.h * 0.5f, Align::Left,
                    row.active ? TextStyleId::BodyStrong : TextStyleId::Body, labelCol, label);
            if (row.stale)
                glyph::draw(dl, glyph::Kind::Caution, dest.right() - 32.0f, dest.y + 12.0f, 20.0f, p.warn);

            // Quick clear button [x].
            const auto clr = slotClearRect(s);
            dl.fill(clr, row.active ? p.surface2 : p.surface1, rad);
            dl.stroke(clr, row.active ? p.borderStrong : p.border, 1.0f, rad);
            dl.text(clr.x + clr.w * 0.5f, clr.y + clr.h * 0.5f, Align::Centre, TextStyleId::BodyStrong,
                    row.active ? p.text1 : p.text3, "\xC3\x97");

            // Bipolar horizontal depth bar (-100%..+100%).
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

            // Numeric depth readout.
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

    static LfoView viewOf(float speed, float depth, float phase, int shape, bool syncOn, int randomStart, int mode,
                          lfo::SyncTable table)
    {
        LfoView v;
        v.shape = shape;
        v.depth01 = lfo::depth01(depth);
        v.phase01 = lfo::phase01(phase);
        v.cycles =
            syncOn
                ? static_cast<float>(static_cast<double>(LfoGraph::kWindowQuarters) / lfo::syncQuarters(speed, table))
                : lfo::speedHz(speed) * LfoGraph::kWindowSeconds;
        v.seed = lfo::seedOf(randomStart);
        v.oneShot = mode == kModeOneShot;
        return v;
    }

    void update(double nowMs) const
    {
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        const float speed = param("lfo.speed", 21), depth = param("lfo.depth", 63), phase = param("lfo.phase", 0);
        const int shape = static_cast<int>(std::lround(param("lfo.shape", 0)));
        const int mode = static_cast<int>(std::lround(param("lfo.triggerMode", 1)));
        const int random = static_cast<int>(std::lround(param("lfo.randomSeeds", 0)));
        const bool syncOn = sync();
        const auto base = viewOf(speed, depth, phase, shape, syncOn, random, mode, syncTable());
        graph_.setShape(base.shape, base.depth01, base.phase01, syncOn, bpm(), base.cycles, base.seed, base.oneShot);
        graph_.setStyle(theme::trackColour(padColour(h, t)), static_cast<int>(std::lround(depth)),
                        ! hasAnyDestination(), param("lfo.bypass", 0) >= 0.5f);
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

    void live(double nowMs, const LfoView& v, bool syncOn, float speed, int mode) const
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

    ScreenHost* host_;
    mutable LfoGraph graph_{};
    mutable bool focusSet_ = false, wasPlaying_ = false;
    mutable double anchorMs_ = 0, lastHit_ = -1e9;
    int selectedSlot_ = 0;
    int dragDepthSlot_ = -1;
};

std::unique_ptr<Widget> makeLfoGraph(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<LfoBody>(a);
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
