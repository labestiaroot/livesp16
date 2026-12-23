// PLAYBACK (07-ui-design/screens/playback.md; UI-235…239, UI-344, UID-700…714; v1 ui/screens/playback). Template
// rail+content, context bar trackContext (BACK + track box). WaveformEditor + OverviewStrip + ZoomGauge of the
// selected track's sample; rail SET SLICE · SET SCALE · REVERSE · GRID SNAP; strip PITCH, START, LOOP START, LENGTH,
// LOOP, TRIGGER MODE (the voice parameters).
//   - START / LOOP START / LENGTH are always stored in sample frames (the engine's unit); END = START + LENGTH.
//     GRID SNAP snaps a dragged START / LOOP START / END flag to the drawn slice grid (the equal grid of N =
//     gridCount, or the moved / added points, SLC-011), PLY-004.
//   - The active cursor is the flag whose value changed last (encoder, lock or drag); the rotary zooms in time about
//     it, SHIFT + rotary zooms vertically (UI-237); a tap on the overview moves the window (M p.36); a drag on a flag
//     moves it with snapping (UI-209).
//   - While a step is held, locked S / L / E positions show as mod ghost flags (UID-707).
// v2: the sample comes from the "samples" view, the slice grid from "slices" (gui/screens/setslice/SliceView.h).
// v1's playback.gridSnap has no catalogue row yet: GRID SNAP reads OFF until the domain provides the key.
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
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace L = layout;
namespace tk = ::gui::tokens;
using Kind = hal::ControlEvent::Kind;
constexpr std::string_view kCursorIds[] = {"playback.start", "playback.loopStart", "playback.length"};
constexpr int kMaxSlices = base::kStepsPerPattern; // SET SLICE: up to 64 slices (SLC-001)
constexpr float kV1FrameSpan = 16777215.0f;         // 2^24 − 1
constexpr int kEditCount = 5;
constexpr std::string_view kEditLabels[kEditCount] = {"TRIM", "NORM", "FADE IN", "FADE OUT", "REV"};
constexpr std::string_view kEditCommands[kEditCount] = {"sample.trim", "sample.normalize", "sample.fadeIn",
                                                        "sample.fadeOut", "sample.reverse"};
constexpr RectF editBarRect(int i) noexcept
{
    return {192.0f + 216.0f * static_cast<float>(i), L::contentTop, 208.0f, 40.0f};
}
static_assert(L::onGrid(editBarRect(0)));
static_assert(L::onGrid(editBarRect(4)));
static_assert(L::onGrid(WaveformEditor::kPlaybackEditor));
static_assert(L::onGrid(WaveformEditor::kPlaybackZoomRail));
static_assert(L::onGrid(WaveformEditor::kOverview));

class PlaybackBody final : public Widget, public RailOwner, public StripOwner
{
public:
    // START / LOOP START / LENGTH step 441 frames a detent: the panel encoder's acceleration is capped by the selected
    // track's sample instead.
    long long stripSteps(int column0, const ColumnSpec& spec, bool fine) const override
    {
        if (column0 < 1 || column0 > 3 || host_ == nullptr)
            return -1;
        if (fine || ! (spec.coarseStep > 0))
            return 0;
        const auto frames = sampleOf(*host_, host_->state().selectedTrack).frames;
        return std::llround(static_cast<double>(frames) / static_cast<double>(spec.coarseStep));
    }

    // START / LOOP START / LENGTH draw their value track over v1's frame span (2^24 − 1 frames, v1's ParamSpec
    // range) while v2 stores up to 2·10^9 frames: a display-only copy of the column's spec, turns keep the catalogue's.
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (column0 < 1 || column0 > 3 || c.spec == nullptr)
            return;
        auto& shown = shownSpecs_[static_cast<std::size_t>(column0 - 1)];
        shown = *c.spec;
        shown.maxValue = std::min(shown.maxValue, kV1FrameSpan);
        c.spec = &shown;
    }

    // The rail (SET SLICE · SET SCALE · REVERSE · GRID SNAP) is the shell's; the rotary zooms the waveform (UI-237), so
    // the rail gets the focus with SHIFT + push (Shell) and turning past GRID SNAP returns it here.
    bool railFocusEnter(int) override { return true; }

    explicit PlaybackBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~PlaybackBody() override
    {
        if (host_ != nullptr && markerPickup_.active())
            host_->clearTouchOverlay();
    }
    RectF bounds() const noexcept override { return {192, L::contentTop, 1072, L::contentH}; }

    // The editor model of the selected track now (also used by the tests).
    WaveformModel model() const
    {
        WaveformModel m;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        view_ = sampleOf(h, t);
        m.colour = theme::trackColour(padColour(h, t));
        m.overview = view_.empty() ? nullptr : view_.overview;
        m.frames = view_.frames;
        m.gridSnap = trackFlag(h, "playback.gridSnap", t);
        m.gridCount = SliceView {}.gridCount;
        if (const auto* sl = h.viewAs<SliceView>("slices")) // the track's slice grid and its points (SLC-011)
        {
            m.gridCount = sl->gridCount;
            const auto n = std::min<std::size_t>(sl->starts.size(), kMaxSlices);
            if (n > 0 && sl->customPoints)
            {
                std::copy_n(sl->starts.begin(), n, points_.begin());
                points_[n] = view_.frames;
                m.slicePoints = {points_.data(), n + 1};
            }
        }
        m.loop = trackFlag(h, "playback.loop", t);
        m.reverse = trackFlag(h, "playback.reverse", t);
        const float vs = trackParam(h, "playback.start", t), vl = trackParam(h, "playback.loopStart", t),
                    vn = trackParam(h, "playback.length", t, static_cast<float>(m.frames));
        m.start = toFrames(vs, m);
        m.loopStart = std::max(m.start, toFrames(vl, m));
        m.end = std::clamp<std::int64_t>(m.start + static_cast<std::int64_t>(vn), m.start, m.frames);
        if (m.end <= m.start)
            m.end = m.frames;
        m.loopStart = std::min(m.loopStart, std::max<std::int64_t>(m.start, m.end - 1));
        const float pos = h.feeds().position(t);
        m.play = pos >= 0 && m.frames > 0 ? static_cast<std::int64_t>(pos * static_cast<float>(m.frames)) : -1;
        // Active cursor: the value that changed last (UID-704).
        const float now[3] = {vs, vl, vn};
        for (int k = 0; k < 3; ++k)
        {
            if (now[k] != last_[k] && seen_)
                active_ = k;
            last_[k] = now[k];
        }
        seen_ = true;
        m.activeCursor = active_;
        // Step hold: the locked positions as ghosts.
        if (st.stepHeld > 0)
            for (int k = 0; k < 3; ++k)
            {
                float v = 0;
                if (h.values().lockOf(kCursorIds[k], st.trackScope(), st.heldPatternStep(), v))
                {
                    m.ghostMask |= static_cast<std::uint8_t>(1u << k);
                    m.lockGhosts[static_cast<std::size_t>(k)] =
                        k == 2 ? std::min(m.frames, m.start + static_cast<std::int64_t>(v)) : toFrames(v, m);
                }
            }
        m.zoomX = zoomX_;
        m.zoomY = zoomY_;
        m.zoomCentre = centre_;
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        editRects_.fill({});
        const auto m = model();
        const bool hasSample = m.frames > 0 && ! view_.empty();
        drawEditBar(dl, ctx, hasSample);
        WaveformEditor::drawEditor(dl, ctx, WaveformEditor::kPlaybackEditor, m);
        WaveformEditor::drawZoomRail(dl, ctx, WaveformEditor::kPlaybackZoomRail, zoomLevel(), zoomYLevel());
        WaveformEditor::drawOverview(dl, ctx, WaveformEditor::kOverview, m);
    }

    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr || index != 2 || ! host_->state().shift)
            return false;
        if (! sampleOf(*host_, host_->state().selectedTrack).empty())
            host_->open("playback.sampleEdit");
        return true;
    }

    bool dirty(double) const override
    {
        return host_ != nullptr && host_->feeds().position(host_->state().selectedTrack) >= 0;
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

private:
    static std::int64_t toFrames(float v, const WaveformModel& m) noexcept
    {
        return std::clamp<std::int64_t>(static_cast<std::int64_t>(v), 0, m.frames);
    }
    // The grid frame nearest to f while GRID SNAP is on (the grid drawn behind the waveform); END may reach the end.
    static std::int64_t snapFrame(std::int64_t f, const WaveformModel& m, bool end) noexcept
    {
        if (! m.gridSnap || m.frames <= 0)
            return f;
        if (m.slicePoints.size() >= 2) // the moved / added points; the last entry is the sample end
        {
            const std::size_t last = m.slicePoints.size() - (end ? 1 : 2);
            std::int64_t best = m.slicePoints[end ? 1 : 0];
            for (std::size_t k = end ? 1 : 0; k <= last; ++k)
                if (std::llabs(m.slicePoints[k] - f) < std::llabs(best - f))
                    best = m.slicePoints[k];
            return best;
        }
        const int n = std::max(1, m.gridCount);
        const auto g = std::clamp<std::int64_t>(std::llround(static_cast<double>(f) * n / static_cast<double>(m.frames)),
                                                end ? 1 : 0, end ? n : n - 1);
        return g * m.frames / n;
    }
    float zoomLevel() const noexcept
    {
        const double maxZoom = std::max(2.0, static_cast<double>(view_.frames) / 1004.0);
        return static_cast<float>(std::log2(zoomX_) / std::log2(maxZoom));
    }
    float zoomYLevel() const noexcept
    {
        return static_cast<float>(std::log2(std::clamp(zoomY_, 1.0, 8.0)) / 3.0);
    }
    void zoom(int detents, bool vertical)
    {
        if (vertical)
        {
            zoomY_ = std::clamp(zoomY_ * std::pow(2.0, detents / 4.0), 1.0, 8.0);
            return;
        }
        const auto m = model();
        const double maxZoom = std::max(1.0, static_cast<double>(m.frames) / 1004.0);
        zoomX_ = std::clamp(zoomX_ * std::pow(2.0, detents / 2.0), 1.0, maxZoom);
        if (m.frames > 0) // zoom about the active cursor (UI-237)
        {
            const std::int64_t at = active_ == 0 ? m.start : active_ == 1 ? m.loopStart : m.end;
            centre_ = static_cast<double>(at) / static_cast<double>(m.frames);
        }
    }
    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
        const auto m = model();
        constexpr auto ed = WaveformEditor::kPlaybackEditor;
        constexpr RectF plot {ed.x + 8.0f, ed.y, ed.w - 16.0f, ed.h};
        const auto ov = WaveformEditor::kOverview;
        if (e.value == touch::kUp)
        {
            if (drag_ >= 0 || markerPickup_.active())
            {
                markerPickup_.end();
                host_->clearTouchOverlay();
            }
            drag_ = -1;
            dragOverview_ = false;
            return true;
        }
        if (e.value == touch::kDrag)
        {
            if (dragOverview_)
            {
                if (m.frames > 0)
                    centre_ = static_cast<double>(std::clamp((x - ov.x - 24.0f) / (ov.w - 48.0f), 0.0f, 1.0f));
                return true;
            }
            if (drag_ >= 0 && m.frames > 0)
            {
                const auto res = markerPickup_.move(x, host_->state().shift);
                if (res.valueChanged)
                {
                    const auto target =
                        std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(
                                                     dragWinStart_ + static_cast<double>(res.value01) * dragWinLen_)),
                                                 0, m.frames);
                    moveCursor(drag_, target, m);
                    publishMarkerOverlay(x, y, drag_, target, view_.sampleRate, res, plot);
                }
                else if (res.phase == touch::GesturePhase::Catching)
                {
                    const std::int64_t curFrame = drag_ == 0 ? m.start : drag_ == 1 ? m.loopStart : m.end;
                    publishMarkerOverlay(x, y, drag_, curFrame, view_.sampleRate, res, plot);
                }
                return true;
            }
            return false;
        }
        if (e.value != touch::kDown)
            return false;
        const bool hasSample = m.frames > 0 && ! view_.empty();
        for (int i = 0; i < kEditCount; ++i)
        {
            const auto r = editBarRect(i);
            if (contains(r, x, y))
            {
                if (hasSample)
                {
                    const int t = (host_->state().selectedTrack - 1) & (base::kTracks - 1);
                    const int sc = host_->state().activeScene();
                    host_->command({kEditCommands[i], t, sc, 0});
                }
                return true;
            }
        }
        constexpr auto zr = WaveformEditor::kPlaybackZoomRail;
        if (contains(zr, x, y))
        {
            const bool vertical = host_->state().shift;
            if (y < zr.y + zr.h * 0.5f)
                zoom(1, vertical);
            else
                zoom(-1, vertical);
            return true;
        }
        if (contains(ov, x, y) && m.frames > 0)
        {
            dragOverview_ = true;
            drag_ = -1;
            centre_ = static_cast<double>(std::clamp((x - ov.x - 24.0f) / (ov.w - 48.0f), 0.0f, 1.0f));
            return true;
        }
        if (! contains(ed, x, y) || m.frames <= 0)
            return contains(ed, x, y);
        const float xs = WaveformEditor::xOf(m, plot, m.start), xl = WaveformEditor::xOf(m, plot, m.loopStart),
                    xe = WaveformEditor::xOf(m, plot, m.end);
        const bool top = y < ed.y + ed.h * 0.5f;
        int best = -1;
        float bestD = 28.0f;
        const float cand[3] = {xs + 12.0f, xl + 12.0f, xe - 12.0f};
        for (int k = 0; k < 3; ++k)
        {
            if ((k == 1 && ! m.loop) || (k == 0) != top)
                continue;
            const float d = std::fabs(cand[k] - x);
            if (d < bestD)
                bestD = d, best = k;
        }
        if (best < 0 && host_->state().shift)
            best = (active_ == 1 && ! m.loop) ? 0 : std::clamp(active_, 0, 2);
        if (best >= 0)
        {
            drag_ = best;
            active_ = best;
            dragWinStart_ = WaveformEditor::windowStart(m);
            dragWinLen_ = std::max(1.0, WaveformEditor::windowLength(m));
            const std::int64_t curFrame = best == 0 ? m.start : best == 1 ? m.loopStart : m.end;
            const float curNorm =
                static_cast<float>(std::clamp((static_cast<double>(curFrame) - dragWinStart_) / dragWinLen_, 0.0, 1.0));
            const auto res = markerPickup_.begin(x, curNorm, plot.x, plot.right(), false, host_->touchPickupMode(),
                                                 host_->state().shift);
            if (res.valueChanged)
            {
                const auto target =
                    std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(
                                                 dragWinStart_ + static_cast<double>(res.value01) * dragWinLen_)),
                                             0, m.frames);
                moveCursor(drag_, target, m);
                publishMarkerOverlay(x, y, drag_, target, view_.sampleRate, res, plot);
            }
        }
        return true;
    }

    void publishMarkerOverlay(float x, float y, int k, std::int64_t frame, double sampleRate,
                              const touch::PickupResult& res, RectF plot) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        ov.ghostValue01 = markerPickup_.startValue01();
        ov.catchDir = markerPickup_.catchDirection();
        ov.targetRect = plot;
        constexpr std::string_view kLabels[3] = {"START", "LOOP", "END"};
        const double rate = sampleRate > 0.0 ? sampleRate : 44100.0;
        const double ms = static_cast<double>(frame) * 1000.0 / rate;
        char val[32]{};
        std::snprintf(val, sizeof val, "%lld (%.0fms)", static_cast<long long>(frame), ms);
        ov.setText(kLabels[std::clamp(k, 0, 2)], val);
        host_->setTouchOverlay(ov);
    }
    void moveCursor(int k, std::int64_t frame, const WaveformModel& m)
    {
        const int t = host_->state().selectedTrack;
        frame = std::clamp<std::int64_t>(snapFrame(frame, m, k == 2), 0, m.frames);
        if (k == 2)
            setTrackParam(*host_, "playback.length", t, static_cast<float>(std::max<std::int64_t>(1, frame - m.start)));
        else
            setTrackParam(*host_, kCursorIds[k], t, static_cast<float>(frame));
    }

    void drawEditBar(DrawList& dl, const UiContext& ctx, bool enabled) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        for (int i = 0; i < kEditCount; ++i)
        {
            const RectF r = editBarRect(i);
            dl.fill(r, enabled ? p.surface2 : p.surface1, rad);
            dl.stroke(r, enabled ? p.borderStrong : p.border, 1.0f, rad);
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Label,
                    enabled ? p.text1 : p.text3, kEditLabels[i]);
            editRects_[static_cast<std::size_t>(i)] = r;
        }
    }

    ScreenHost* host_;
    touch::TouchPickup1D markerPickup_{};
    bool dragOverview_ = false;
    double dragWinStart_ = 0.0, dragWinLen_ = 1.0;
    double zoomX_ = 1, zoomY_ = 1, centre_ = 0.5;
    int drag_ = -1;
    mutable SampleView view_ {};
    mutable std::array<RectF, kEditCount> editRects_ {};
    mutable std::array<std::int64_t, kMaxSlices + 1> points_ {};
    mutable std::array<ColumnSpec, 3> shownSpecs_ {};
    mutable float last_[3] = {0, 0, 0};
    mutable bool seen_ = false;
    mutable int active_ = 0;
};

std::unique_ptr<Widget> makeWaveformEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<PlaybackBody>(a);
}
constexpr RailItemSpec kPlaybackRail[] = {{RailItemSpec::Kind::Button, "SET SLICE", "track.playback.setSlice"},
                                          {RailItemSpec::Kind::Button, "SET SCALE", "track.playback.setScale"},
                                          {RailItemSpec::Kind::Toggle, "REVERSE", {}, "playback.reverse"},
                                          {RailItemSpec::Kind::Toggle, "GRID SNAP", {}, "playback.gridSnap"}};
} // namespace

void registerPlayback(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("WaveformEditor", &makeWaveformEditor);
    screens.add(ScreenSpec {.id = "track.playback",
                            .title = "PLAYBACK",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kPlaybackRail,
                            .bodyComponent = "WaveformEditor",
                            .strip = {"PLAYBACK",
                                      {"playback.pitch", "playback.start", "playback.loopStart", "playback.length",
                                       "playback.loop", "track.triggerMode"}}});
}
} // namespace gui::screens
