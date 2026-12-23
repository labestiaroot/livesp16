// SET SLICE (07-ui-design/screens/playback.md "SET SLICE", "GRID SLICE popup"; UI-298, UI-344, UI-403; UID-708…710;
// spec 02-features/slicing.md SLC-001…006; v1 ui/screens/setslice). Template rail+content, context bar trackContext,
// breadcrumb HOME › TRACK MENU › PLAYBACK › SET SLICE.
//   rail     ADD SLICE (a point at the playhead inside the current slice, else its mid-point) · DELETE SLICE (disabled
//            in place for slice 1 and grid points: only added points are deleted, UID-341) · GRID SLICE (the popup
//            `slice.grid`: 2 … 64, current ✓; a count change that discards moved / added points asks first)
//   body     the selected track's waveform with a line per slice start (current `accent`), numbered boxes above and
//            below for the AREA's 16 slices; overview strip with a tick per slice; zoom gauge. The rotary zooms about
//            the current slice (SHIFT: vertical); a tap on the editor selects the slice under it; a tap on the
//            overview moves the window; a pad hit in SLICE mode selects its slice (SliceView::lastPadSlice).
//   strip    SLICE No. (1–N) · POSITION (moves the current slice's start, ‹ ›: coarse = frames / 128 per detent, SHIFT
//            = 1 frame) · START · END (read-only frames, time sub-readout) · AREA (which 16 slices the pads play, ‹ ›).
//            These are the screen's own columns (v1's UI-only slice.* view values), not parameters.
// v2: the slices come from the "slices" view, the edits are UiCommands (setslice/Commands.md) — the domain applies
// them as one undo step each, with the zero-crossing snap of coarse moves (SLC-006).
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kPlot {WaveformEditor::kEditor.x + 8.0f, WaveformEditor::kEditor.y,
                       WaveformEditor::kEditor.w - 16.0f, WaveformEditor::kEditor.h};
constexpr int kMaxSlices = base::kStepsPerPattern; // up to 64 slices (SLC-001)
constexpr int kPadsPerArea = base::kPads;          // an AREA is the 16 slices the pads play
constexpr std::int64_t kCoarseDetents = 128;       // PLY-002: a POSITION detent = frames / 128
constexpr float kMaxExactFrames = 16777215.0f;     // 2^24 − 1 (v1's slice.start / slice.end span)

int formatInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
int formatRelative(const void*, float, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "\xE2\x80\xB9 \xE2\x80\xBA"); // ‹ ›
}
constexpr ColumnSpec column(std::string_view label, float lo, float hi, int (*format)(const void*, float, char*,
                                                                                      int) noexcept) noexcept
{
    ColumnSpec c;
    c.label = label;
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = lo;
    c.maxValue = hi;
    c.format = format;
    return c;
}
// The strip's columns (v1 core/params/catalogue/slice.cpp view values), keyed as v1 named them.
constexpr std::string_view kKeys[] = {"slice.selected", "slice.position", "slice.start",
                                      "slice.end",      "slice.area",     "slice.colour"};
const ColumnSpec kColumns[] = {column("SLICE No.", 1, kMaxSlices, &formatInt), column("POSITION", -1, 1, &formatRelative),
                               column("START", 0, kMaxExactFrames, &formatInt),
                               column("END", 0, kMaxExactFrames, &formatInt), column("AREA", -1, 1, &formatRelative),
                               column("COLOUR", 1, base::kTracks, &formatInt)};
constexpr float kDefaults[] = {1, 0, 0, 0, 0, 1};

class SetSliceBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit SetSliceBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~SetSliceBody() override
    {
        if (host_ != nullptr && markerPickup_.active())
            host_->clearTouchOverlay();
    }
    RectF bounds() const noexcept override { return {192, L::contentTop, 1072, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (! focusSet_) // ADD SLICE holds the rail focus on entry (set-slice.svg)
        {
            focusSet_ = true;
            if (ctx.focus.focused < 0)
                ctx.focus.focused = 0;
        }
        const auto m = model();
        WaveformEditor::drawEditor(dl, ctx, WaveformEditor::kEditor, m);
        WaveformEditor::drawZoomRail(dl, ctx, WaveformEditor::kZoomRail, zoomLevel(),
                                     static_cast<float>(std::log2(std::clamp(zoomY_, 1.0, 8.0)) / 3.0));
        WaveformEditor::drawOverview(dl, ctx, WaveformEditor::kOverview, m);
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        const auto* sl = host_->viewAs<SliceView>("slices");
        return host_->feeds().position(host_->state().selectedTrack) >= 0 ||
               (sl != nullptr && sl->lastHitMs != seenHit_);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            zoom(e.value, host_->state().shift);
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }

    // ---- rail ----
    // The rotary moves the rail from entry (ADD SLICE focused); turning past GRID SLICE gives it to the waveform zoom,
    // SHIFT + push toggles between the two (Shell).
    bool railFocusEnter(int) override { return true; }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        const auto v = view();
        if (index == 0)
            st.disabled = v.frames <= 0 || ! v.canAdd;
        else if (index == 1)
            st.disabled = ! deletable(v, v.selected);
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        const auto v = view();
        if (index == 0)
        {
            if (host_->state().shift)
            {
                if (v.frames > 0)
                    host_->command({"slice.auto", host_->state().activeScene(), v.track, 50});
                return true;
            }
            if (v.frames > 0 && v.canAdd) // the domain adds a point inside the current slice and reports it in the view
            {
                host_->command({"slice.add", v.track, v.selected, static_cast<int>(std::max<std::int64_t>(-1, playFrame(v)))});
                selectNext_ = true;
            }
            return true; // disabled: nothing
        }
        if (index == 1)
        {
            if (deletable(v, v.selected))
            {
                host_->command({"slice.delete", v.track, v.selected, 0});
                selected_ = v.selected - 1;
            }
            return true;
        }
        if (index == 2)
        {
            host_->open("slice.grid"); // GRID SLICE: 2 … 64 (the popup asks before discarding edited points, UI-296)
            return true;
        }
        return false;
    }

    // ---- strip ----
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        for (std::size_t k = 0; k < std::size(kKeys); ++k)
            if (kKeys[k] == key)
                return &kColumns[k];
        return nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (column < 0 || column >= static_cast<int>(std::size(kKeys)) || c.spec != &kColumns[column])
            return;
        c.value = kDefaults[column];
        const auto v = view();
        const int count = static_cast<int>(v.starts.size());
        if (v.frames <= 0 || count == 0)
        {
            c.disabled = column != 0;
            if (column == 0)
                c.valueText = "1";
            return;
        }
        const std::int64_t a = v.starts[static_cast<std::size_t>(v.selected)];
        const std::int64_t b = v.selected + 1 < count ? v.starts[static_cast<std::size_t>(v.selected + 1)] : v.frames;
        switch (column)
        {
        case 0:
            std::snprintf(text_[0].data(), text_[0].size(), "%d", v.selected + 1);
            c.value = static_cast<float>(v.selected + 1);
            c.valueText = text_[0].data();
            break;
        case 1:
        case 4:
            c.valueText = "\xE2\x80\xB9 \xE2\x80\xBA"; // ‹ › (relative)
            c.stepped = true;
            break;
        case 2:
        case 3:
        {
            const std::int64_t f = column == 2 ? a : b;
            const auto k = static_cast<std::size_t>(column);
            std::snprintf(text_[k].data(), text_[k].size(), "%lld", static_cast<long long>(f));
            c.value = static_cast<float>(f);
            c.valueText = text_[k].data();
            c.subReadout = timeText(f, v.rate, sub_[k - 2]);
            c.readOnly = true;
            break;
        }
        case 5:
        {
            const int col = static_cast<int>(v.colours[static_cast<std::size_t>(v.selected)]) & (base::kTracks - 1);
            std::snprintf(text_[4].data(), text_[4].size(), "%d", col + 1);
            c.value = static_cast<float>(col + 1);
            c.valueText = text_[4].data();
            break;
        }
        default:
            break;
        }
    }
    long long stripSteps(int column, const ColumnSpec&, bool fine) const override
    {
        if (column != 1 || fine)
            return 0; // SLICE No. and AREA walk entry by entry
        const auto v = view();
        return v.frames > 0 ? v.frames / coarseStep(v.frames) : 0; // POSITION: frames / 128 a detent
    }
    bool stripTurn(int column, const ColumnSpec&, int detents, bool fine) override
    {
        if (host_ == nullptr)
            return true;
        const auto v = view();
        const int count = static_cast<int>(v.starts.size());
        switch (column)
        {
        case 0:
            selected_ = std::clamp(v.selected + detents, 0, std::max(0, count - 1));
            return true;
        case 1:
        {
            if (v.frames <= 0 || count == 0)
                return true;
            const std::int64_t target =
                v.starts[static_cast<std::size_t>(v.selected)] + (fine ? 1 : coarseStep(v.frames)) * detents;
            // the domain snaps a coarse move to a zero crossing within ±5 ms (SLC-006)
            host_->command({fine ? "slice.moveFine" : "slice.move", v.track, v.selected,
                            static_cast<int>(std::clamp<std::int64_t>(target, 0, v.frames))});
            return true;
        }
        case 4:
        {
            const int areas = std::max(1, (count + kPadsPerArea - 1) / kPadsPerArea);
            const int area = std::clamp(v.area + detents, 0, areas - 1);
            if (area != v.area)
            {
                host_->command({"slice.area", v.track, area, 0});
                selected_ = area * kPadsPerArea; // the AREA's first slice
            }
            return true;
        }
        case 5:
        {
            if (v.frames <= 0 || count == 0)
                return true;
            const int cur = static_cast<int>(v.colours[static_cast<std::size_t>(v.selected)]) & (base::kTracks - 1);
            host_->command({"slice.setColour", v.track, v.selected, ((cur + detents) % 16 + 16) % 16});
            return true;
        }
        default:
            return true; // START / END are readouts
        }
    }

    // The editor model now (also used by the tests).
    WaveformModel model() const
    {
        WaveformModel m;
        if (host_ == nullptr)
            return m;
        const auto v = view();
        m.colour = theme::trackColour(padColour(*host_, host_->state().selectedTrack));
        m.overview = v.sample.empty() ? nullptr : v.sample.overview;
        m.frames = v.frames;
        m.start = 0;
        m.end = v.frames;
        m.gridCount = 0;
        const int count = static_cast<int>(v.starts.size());
        m.slices = count;
        m.currentSlice = count > 0 ? v.selected + 1 : 0;
        if (count > 0)
        {
            std::copy(v.starts.begin(), v.starts.end(), points_.begin());
            points_[static_cast<std::size_t>(count)] = v.frames;
            m.slicePoints = {points_.data(), static_cast<std::size_t>(count + 1)};
        }
        m.slicesEdited = v.edited;
        m.firstBox = v.area * kPadsPerArea;
        m.play = playFrame(v);
        m.zoomX = zoomX_;
        m.zoomY = zoomY_;
        m.zoomCentre = centre_;
        return m;
    }

private:
    struct View
    {
        int track = 0; // 0-based
        SampleView sample {};
        std::int64_t frames = 0;
        double rate = 44100;
        std::span<const std::int64_t> starts {};
        std::uint64_t edited = 0, deletable = 0;
        bool canAdd = false;
        int area = 0, selected = 0;
        std::array<std::int8_t, kMaxSlices> colours {};
    };

    static std::int64_t coarseStep(std::int64_t frames) noexcept
    {
        return frames / kCoarseDetents > 1 ? frames / kCoarseDetents : 1;
    }
    static bool deletable(const View& v, int k) noexcept
    {
        return k > 0 && k < static_cast<int>(v.starts.size()) && (v.deletable >> k & 1u) != 0;
    }

    View view() const
    {
        View v;
        v.track = (host_->state().selectedTrack - 1) & (base::kTracks - 1);
        v.sample = sampleOf(*host_, v.track + 1);
        v.frames = v.sample.empty() ? 0 : v.sample.frames;
        v.rate = v.sample.sampleRate > 0 ? v.sample.sampleRate : 44100.0;
        if (const auto* sl = host_->viewAs<SliceView>("slices"); sl != nullptr && v.frames > 0)
        {
            v.starts = sl->starts.first(std::min<std::size_t>(sl->starts.size(), kMaxSlices));
            v.edited = sl->edited;
            v.deletable = sl->deletable;
            v.canAdd = sl->canAdd;
            v.area = sl->area;
            v.colours = sl->colours;
            // A pad hit in SLICE mode selects its slice (SLICE No. "also set by hitting a pad").
            if (sl->lastHitMs != seenHit_)
            {
                if (sl->lastPadSlice >= 0)
                    selected_ = sl->lastPadSlice;
                seenHit_ = sl->lastHitMs;
            }
        }
        const int count = static_cast<int>(v.starts.size());
        if (selectNext_ && count > lastCount_ && lastCount_ > 0) // ADD SLICE: the new point starts the next slice
            selected_ = std::min(selected_ + 1, count - 1);
        if (count != lastCount_)
        {
            selectNext_ = false;
            lastCount_ = count;
        }
        v.selected = std::clamp(selected_, 0, std::max(0, count - 1));
        return v;
    }
    std::int64_t playFrame(const View& v) const
    {
        const float pos = host_->feeds().position(v.track + 1);
        return pos >= 0 && v.frames > 0 ? static_cast<std::int64_t>(pos * static_cast<float>(v.frames)) : -1;
    }
    static std::string_view timeText(std::int64_t f, double rate, std::array<char, 24>& buf)
    {
        const double sec = static_cast<double>(f) / rate;
        const int minutes = static_cast<int>(sec / 60.0);
        std::snprintf(buf.data(), buf.size(), "%d:%06.3f", minutes, sec - 60.0 * minutes);
        return buf.data();
    }
    float zoomLevel() const noexcept
    {
        const auto v = view();
        const double maxZoom = std::max(2.0, static_cast<double>(v.frames) / 944.0);
        return static_cast<float>(std::log2(zoomX_) / std::log2(maxZoom));
    }
    void zoom(int detents, bool vertical)
    {
        if (vertical)
        {
            zoomY_ = std::clamp(zoomY_ * std::pow(2.0, detents / 4.0), 1.0, 8.0);
            return;
        }
        const auto v = view();
        const double maxZoom = std::max(1.0, static_cast<double>(v.frames) / 944.0);
        zoomX_ = std::clamp(zoomX_ * std::pow(2.0, detents / 2.0), 1.0, maxZoom);
        if (v.frames > 0 && ! v.starts.empty()) // about the current slice's start (SLC-006)
            centre_ = static_cast<double>(v.starts[static_cast<std::size_t>(v.selected)]) / static_cast<double>(v.frames);
    }
    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto v = view();
        const auto ov = WaveformEditor::kOverview;
        if (e.value == touch::kUp)
        {
            if (dragSlice_ >= 0 || markerPickup_.active())
            {
                markerPickup_.end();
                host_->clearTouchOverlay();
            }
            dragSlice_ = -1;
            dragOverview_ = false;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (dragOverview_)
            {
                if (v.frames > 0)
                    centre_ = static_cast<double>(std::clamp((x - ov.x - 24.0f) / (ov.w - 48.0f), 0.0f, 1.0f));
                return true;
            }
            if (dragSlice_ >= 0 && v.frames > 0 && dragSlice_ < static_cast<int>(v.starts.size()))
            {
                const bool fine = host_->state().shift;
                const auto res = markerPickup_.move(x, fine);
                if (res.valueChanged)
                {
                    const auto target =
                        std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(
                                                     dragWinStart_ + static_cast<double>(res.value01) * dragWinLen_)),
                                                 0, v.frames);
                    host_->command(
                        {fine ? "slice.moveFine" : "slice.move", v.track, dragSlice_, static_cast<int>(target)});
                    publishSliceOverlay(x, y, dragSlice_, target, v.rate, res);
                }
                else if (res.phase == touch::GesturePhase::Catching)
                {
                    publishSliceOverlay(x, y, dragSlice_, v.starts[static_cast<std::size_t>(dragSlice_)], v.rate, res);
                }
                return true;
            }
            return contains(WaveformEditor::kEditor, x, y);
        }
        if (e.value != touch::kDown)
            return false;
        if (contains(ov, x, y) && v.frames > 0)
        {
            dragOverview_ = true;
            dragSlice_ = -1;
            centre_ = static_cast<double>(std::clamp((x - ov.x - 24.0f) / (ov.w - 48.0f), 0.0f, 1.0f));
            return true;
        }
        if (! contains(WaveformEditor::kEditor, x, y))
            return false;
        if (v.frames <= 0 || v.starts.empty())
            return true;
        const auto m = model();
        const int count = static_cast<int>(v.starts.size());
        int bestSlice = -1;
        float bestD = 28.0f;
        for (int k = 0; k < count; ++k)
        {
            const float sx = WaveformEditor::xOf(m, kPlot, v.starts[static_cast<std::size_t>(k)]);
            const float d = std::fabs(sx - x);
            if (d < bestD)
                bestD = d, bestSlice = k;
        }
        if (bestSlice >= 0)
        {
            selected_ = bestSlice;
            dragSlice_ = bestSlice;
        }
        else
        {
            const std::int64_t f = WaveformEditor::frameAt(m, kPlot, x);
            for (int k = count - 1; k >= 0; --k)
                if (f >= v.starts[static_cast<std::size_t>(k)])
                {
                    selected_ = k;
                    break;
                }
            dragSlice_ = host_->state().shift ? std::clamp(selected_, 0, count - 1) : -1;
        }
        if (dragSlice_ >= 0)
        {
            dragWinStart_ = WaveformEditor::windowStart(m);
            dragWinLen_ = std::max(1.0, WaveformEditor::windowLength(m));
            const std::int64_t curFrame = v.starts[static_cast<std::size_t>(dragSlice_)];
            const float curNorm =
                static_cast<float>(std::clamp((static_cast<double>(curFrame) - dragWinStart_) / dragWinLen_, 0.0, 1.0));
            const auto res = markerPickup_.begin(x, curNorm, kPlot.x, kPlot.right(), false, host_->touchPickupMode(),
                                                 host_->state().shift);
            if (res.valueChanged)
            {
                const auto target =
                    std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(
                                                 dragWinStart_ + static_cast<double>(res.value01) * dragWinLen_)),
                                             0, v.frames);
                host_->command({"slice.moveFine", v.track, dragSlice_, static_cast<int>(target)});
                publishSliceOverlay(x, y, dragSlice_, target, v.rate, res);
            }
        }
        return true;
    }

    void publishSliceOverlay(float x, float y, int sliceIdx, std::int64_t frame, double rate,
                             const touch::PickupResult& res) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        ov.ghostValue01 = markerPickup_.startValue01();
        ov.catchDir = markerPickup_.catchDirection();
        ov.targetRect = kPlot;
        char lbl[24]{}, val[32]{};
        std::snprintf(lbl, sizeof lbl, "SLICE %d", sliceIdx + 1);
        const double ms = rate > 0.0 ? static_cast<double>(frame) * 1000.0 / rate : 0.0;
        std::snprintf(val, sizeof val, "%lld (%.0fms)", static_cast<long long>(frame), ms);
        ov.setText(lbl, val);
        host_->setTouchOverlay(ov);
    }

    ScreenHost* host_;
    touch::TouchPickup1D markerPickup_{};
    int dragSlice_ = -1;
    bool dragOverview_ = false;
    double dragWinStart_ = 0.0, dragWinLen_ = 1.0;
    double zoomX_ = 1, zoomY_ = 1, centre_ = 0.5;
    mutable int selected_ = 0, lastCount_ = 0;
    mutable bool selectNext_ = false;
    mutable double seenHit_ = 0;
    mutable bool focusSet_ = false;
    mutable std::array<std::int64_t, kMaxSlices + 1> points_ {};
    mutable std::array<std::array<char, 24>, 5> text_ {};
    mutable std::array<std::array<char, 24>, 2> sub_ {};
};

std::unique_ptr<Widget> makeSliceEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SetSliceBody>(a);
}

constexpr RailItemSpec kSliceRail[] = {{RailItemSpec::Kind::Button, "ADD SLICE"},
                                       {RailItemSpec::Kind::Button, "DELETE SLICE"},
                                       {RailItemSpec::Kind::Button, "GRID SLICE"}};
} // namespace

void registerSetSlice(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SliceEditor", &makeSliceEditor);
    screens.add(ScreenSpec {.id = "track.playback.setSlice",
                            .title = "SET SLICE",
                            .parent = "track.playback",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kSliceRail,
                            .bodyComponent = "SliceEditor",
                            .strip = {"SET SLICE",
                                      {"slice.selected", "slice.position", "slice.start", "slice.end", "slice.area",
                                       "slice.colour"}}});
}
} // namespace gui::screens
