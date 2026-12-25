// SAMPLING/EDIT (07-ui-design/screens/sampling.md, UID-775…784; 03-ui/screens.md UI-320…324; SMP-001…010; v1
// ui/screens/sampling/SamplingScreen.cpp). Screen id `sampling.edit`, parent TRACK MENU, template rail + meter +
// content (the INPUT meter at x 224 between the rail and the editor), context bar trackContext with SCENE | PATTERN
// greyed (switching is blocked while the screen is open, SMP-008).
//   - Rail: REC (Rec Toggle: off / standby blinking / recording; the status-row REC mirrors it), SOFT LIMITER
//     (project.softLimiter, LED warn), EDIT (popup `sampling.editList`), SAVE CHANGES (popup `sampling.saveSelection`)
//     — EDIT and SAVE CHANGES are disabled with no sample and while recording (UID-782). The REC key does what the
//     REC item does while the screen is open.
//   - Editor: recording — the take grows left to right in the track colour (only the ring frames written since the
//     last frame are folded into the 280 column buckets), a 2 lpx `rec` write head, the elapsed chip; standby — the
//     chip WAITING FOR THRESHOLD / WAITING FOR PLAY / STARTS IN n BEATS; afterwards the track's take in the PLAYBACK
//     editor with the S / E flags (SELECTION START / END); empty — `Press REC or hit a pad to record` (UID-783).
//   - SOURCE chip at the editor's top right: the side (INT / USB), the device (LINE IN, RESAMPLE or the USB
//     interface's name) and the channel; a tap opens SAMPLING SOURCE (popup `sampling.source`), not while recording.
//   - Knobs SOURCE (its device under the value), REC THRESHOLD (a warn line on the INPUT meter; inactive while REC
//   QUANTIZE is on), REC LENGTH,
//     REC QUANTIZE, SELECTION START, SELECTION END (the take's playback.start / start + length). Every column is
//     disabled while recording (UI-320).
//   - Pads (PLAY / TRACK pad mode, no SHIFT): a hit records into that pad's track like REC does; the same pad again
//     during its take drops it; other pads keep the take's track selected.
//   - Leaving with an unsaved take asks `Discard the recording?` (popup `sampling.discard`, UID-784, LeaveGuard).
//   - Rotary: the rail; SHIFT + rotary zooms about the last-touched flag.
// v1 drove the sampler itself (m5::SamplingHost); here the app's sampling session publishes the capture hub and the
// take's document side in the "sampling" view (SamplingView.h) and takes UiCommands (sampling/Commands.md).
#include "gui/screens/sampling/SamplingParts.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/playback/SampleView.h"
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
namespace tk = ::gui::tokens;
namespace L = layout;
namespace smp = sampling;
using Kind = hal::ControlEvent::Kind;
using smp::RecState;

// PR-D2 D-09/D-15: Rail 160 (16..176), Meter 88 (192..280), Editor+Overview 916 (296..1212), ZoomGauge 44 (1220..1264).
constexpr RectF kEditor{296, L::editorY, 916, L::editorH}, kOverview{296, L::overviewY, 916, L::overviewH};
constexpr int kRailRec = 0, kRailEdit = 2, kRailSave = 3;
constexpr int kColSource = 0, kColThreshold = 1, kColQuantize = 3, kColSelStart = 4, kColSelEnd = 5; // the strip
constexpr int kColumns = 300; // 900 lpx at a 3 lpx pitch
constexpr float kPlotX = 304, kPlotW = 900;
static_assert(L::onGrid(kEditor) && L::onGrid(kOverview));
static_assert(L::insideTemplate(BodyTemplate::RailMeterContent, kEditor) &&
              L::insideTemplate(BodyTemplate::RailMeterContent, kOverview));

int asInt(float v) noexcept
{
    return static_cast<int>(std::lround(v));
}

class SamplingEdit final : public Widget, public RailOwner, public StripOwner, public LeaveGuard
{
public:
    explicit SamplingEdit(const BodyArgs& a) : host_(a.host), settings_(a.host)
    {
        if (host_ != nullptr) // SMP-008 / SCN-051 scene switching blocked, the input monitor on (MIX-050)
            host_->command({"sampling.screen", 1, 0, 0});
    }
    ~SamplingEdit() override
    {
        if (host_ == nullptr)
            return;
        if (markerPickup_.active())
            host_->clearTouchOverlay();
        if (recording()) // leaving stops a take in progress
            host_->command({"sampling.stop", track(), scene(), 0});
        host_->command({"sampling.screen", 0, 0, 0});
    }
    RectF bounds() const noexcept override { return {192, L::contentTop, 1072, L::contentH}; }
    int scene() const noexcept { return host_->state().activeScene(); }
    int track() const noexcept { return (host_->state().selectedTrack - 1) & (base::kTracks - 1); }
    const base::capture::CaptureHub* hub() const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr ? v->hub : nullptr;
    }
    RecState recState() const noexcept
    {
        const auto* hb = hub();
        if (hb == nullptr)
            return RecState::Idle;
        const auto& s = hb->status;
        if (s.takeTrack.load(std::memory_order_relaxed) != track() ||
            s.takeScene.load(std::memory_order_relaxed) != scene())
            return RecState::Idle;
        return static_cast<RecState>(s.state.load(std::memory_order_acquire));
    }
    bool recording() const noexcept
    {
        const auto s = recState();
        return s == RecState::Standby || s == RecState::Recording;
    }
    SampleView sample() const { return sampleOf(*host_, track() + 1); }
    bool hasSample() const { return ! sample().empty(); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        autoTrimRect_ = normalizeRect_ = zeroCrossRect_ = takeRect_ = {};
        auto& st = host_->state();
        st.sceneLocked = true; // UID-776
        drawnPadMuteView_ = st.padMuteView;
        const auto rs = recState();
        st.samplerRec = rs == RecState::Recording || (rs == RecState::Standby && std::fmod(ctx.nowMs, 1000.0) < 500.0);
        input_.update(hub(), ctx.nowMs);
        smp::drawInputMeter(dl, ctx, input_, quantized() ? -120.0f : smp::thresholdDb(settings_.get(kSmpThreshold)));
        if (rs == RecState::Standby || rs == RecState::Recording)
        {
            grow(rs);
            drawRecording(dl, ctx, rs);
            WaveformEditor::drawOverview(dl, ctx, kOverview, WaveformModel{});
            WaveformEditor::drawZoomGauge(dl, ctx, WaveformEditor::kGaugeX, WaveformEditor::kGaugeY, 0);
            sourceChip(dl, ctx);
        }
        else
        {
            const auto m = editorModel();
            WaveformEditor::drawEditor(dl, ctx, kEditor, m);
            WaveformEditor::drawOverview(dl, ctx, kOverview, m);
            WaveformEditor::drawZoomGauge(dl, ctx, WaveformEditor::kGaugeX, WaveformEditor::kGaugeY, zoomLevel(m));
            if (m.overview == nullptr)
                dl.text(kEditor.x + kEditor.w / 2, kEditor.y + kEditor.h / 2, Align::Centre, TextStyleId::Body,
                        ctx.palette.text2, "Press REC or hit a pad to record");
            sourceChip(dl, ctx);
            drawActionPills(dl, ctx);
        }
        if (st.padMuteView != UiState::PadMuteView::None)
            dl.stroke(kEditor, st.padMuteView == UiState::PadMuteView::Solo ? ctx.palette.warn : ctx.palette.accent,
                      2.0f, 0.0f);
    }
    void sourceChip(DrawList& dl, const UiContext& ctx) const
    {
        chipRect_ = smp::drawSourceChip(dl, ctx, *host_, kEditor.right() - 24, kEditor.y + 16,
                                        asInt(settings_.get(kSmpSource)), ! recording());
    }
    void drawActionPills(DrawList& dl, const UiContext& ctx) const
    {
        const auto* v = settings_.view();
        if (v == nullptr || (! v->canAutoProcess && v->takeCount <= 0))
            return;
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        constexpr float kPillY = kEditor.y + 56.0f, kPillH = 24, kGap = 8;
        float right = kEditor.right() - 24;
        auto drawPill = [&](float w, std::uint32_t bg, std::uint32_t border, std::uint32_t ink, std::string_view label)
        {
            const RectF r{right - w, kPillY, w, kPillH};
            dl.fill(r, bg, rad);
            dl.stroke(r, border, ctx.style.outlineWidth, rad);
            dl.text(r.x + r.w / 2, r.y + r.h / 2, Align::Centre, TextStyleId::Caption, ink, label);
            right = r.x - kGap;
            return r;
        };
        if (v->takeCount > 1)
        {
            const int shown = std::clamp(v->activeTake + 1, 1, v->takeCount);
            const int n = std::snprintf(takeText_.data(), takeText_.size(), "TAKE %d/%d", shown, v->takeCount);
            const std::string_view label{takeText_.data(), static_cast<std::size_t>(std::max(0, n))};
            takeRect_ = drawPill(88, theme::withOpacity(p.accent, 0.16f), p.accent, p.accent, label);
        }
        const bool active = v->canAutoProcess;
        const auto bg = active ? p.surface2 : p.surface1;
        const auto border = active ? p.borderStrong : p.border;
        const auto ink = active ? p.text1 : p.text3;
        zeroCrossRect_ = drawPill(84, bg, border, ink, "Z-CROSS");
        normalizeRect_ = drawPill(96, bg, border, ink, "NORMALIZE");
        autoTrimRect_ = drawPill(96, bg, border, ink, "AUTO TRIM");
    }
    bool dirty(double) const override
    {
        return hub() != nullptr || (host_ != nullptr && host_->state().padMuteView != drawnPadMuteView_);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (! host_->state().shift)
                return false; // the rail takes the rotary
            zoom(e.value);
            return true;
        }
        if (e.control == hal::Control::Rec && e.kind == Kind::Press)
        {
            toggleRec();
            return true;
        }
        if (hal::isPad(e.control) && e.kind == Kind::Press)
            return padHit(hal::indexOf(e.control) - 1);
        if (touch::isTouch(e))
            return touchAt(e);
        return false;
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return true;
        switch (index)
        {
        case kRailRec:
            toggleRec();
            return true;
        case kRailEdit: // BAR, BPM, SAVE SELECTION ›, NORMALIZE ›, FADE IN ›, FADE OUT › (UID-781)
            if (! recording() && hasSample())
                host_->open("sampling.editList");
            return true;
        case kRailSave: // SAVE SELECTION: CANCEL · SAVE & REPLACE · SAVE (UID-780)
            if (! recording() && hasSample())
                host_->open("sampling.saveSelection");
            return true;
        default:
            return false; // SOFT LIMITER: the shell's toggle of project.softLimiter
        }
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ == nullptr)
            return;
        if (index == 1)
            st.onColour = theme::palette(host_->state().dark).warn;
        else if (index == kRailEdit || index == kRailSave)
            st.disabled = recording() || ! hasSample();
    }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index != kRailRec)
            return false;
        const auto rs = recState();
        smp::drawRecItem(dl, ctx, L::railItem(0),
                         rs == RecState::Recording ? smp::RecLed::Recording
                         : rs == RecState::Standby ? smp::RecLed::Standby
                                                   : smp::RecLed::Off,
                         st.focused, ctx.nowMs);
        return true;
    }
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        if (key == "sampling.selStart" || key == "sampling.selEnd")
            return &smp::selectionColumn(key == "sampling.selStart");
        return smp::Settings::columnOf(key);
    }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr || host_ == nullptr)
            return;
        const bool rec = recording();
        if (const int k = smp::Settings::indexOf(c.spec); k >= 0)
        {
            c.value = settings_.get(k);
            auto& t = text_[static_cast<std::size_t>(column0)];
            const int len = c.spec->formatValue(c.value, t.data(), static_cast<int>(t.size()));
            c.valueText = {t.data(), static_cast<std::size_t>(std::max(0, len))};
        }
        if (rec)
            c.disabled = true; // UI-320
        if (column0 == kColThreshold && quantized())
        {
            c.inactive = true; // REC QUANTIZE starts the take, not the level
            c.subReadout = "QUANTIZE ON";
        }
        if (column0 == kColSource) // the device; an input the running devices lack records silence
        {
            const auto device = smp::sourceDeviceName(*host_, asInt(c.value)); // copied: the view refills
            const int n = smp::sourcePresent(*host_, asInt(c.value))
                              ? std::snprintf(device_.data(), device_.size(), "%.*s", static_cast<int>(device.size()),
                                              device.data())
                              : std::snprintf(device_.data(), device_.size(), "/!\\ NOT CONNECTED");
            c.subReadout = {device_.data(),
                            static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(device_.size()) - 1))};
        }
        if (column0 == kColQuantize)
        {
            static constexpr std::string_view kBars[] = {"AT ONCE", "", "", "= 1 BAR", "= 2 BARS", "= 4 BARS"};
            c.subReadout = kBars[std::clamp(asInt(c.value), 0, 5)];
        }
        if (column0 == kColSelStart || column0 == kColSelEnd)
        {
            const bool first = column0 == kColSelStart;
            const auto s = sample();
            std::int64_t start = 0, end = 0;
            selection(start, end);
            auto& t = text_[static_cast<std::size_t>(column0)];
            int len = 0;
            if (s.empty() || (rec && ! first))
                len = std::snprintf(t.data(), t.size(), "%s", first ? "0" : "\xE2\x80\x94"); // —
            else
                len = std::snprintf(t.data(), t.size(), "%lld", static_cast<long long>(first ? start : end));
            c.valueText = {t.data(), static_cast<std::size_t>(std::max(0, len))};
            c.value = s.empty()
                          ? 0.0f
                          : static_cast<float>(static_cast<double>(first ? start : end) /
                                               static_cast<double>(s.frames) * static_cast<double>(c.spec->maxValue));
        }
    }
    long long stripSteps(int column0, const ColumnSpec&, bool fine) const override
    {
        if (column0 != kColSelStart && column0 != kColSelEnd)
            return -1;
        if (fine)
            return 0;
        return static_cast<long long>(zoomX_ * kColumns); // one editor column per detent across the whole sample
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (const int k = smp::Settings::indexOf(&spec); k >= 0)
        {
            if (! recording()) // fixed while a take records (UI-320)
                settings_.set(k, spec.step(settings_.get(k), detents, fine));
            return true;
        }
        if (column0 != kColSelStart && column0 != kColSelEnd)
            return false;
        if (recording())
            return true;
        const auto s = sample();
        if (s.empty())
            return true;
        std::int64_t start = 0, end = 0;
        selection(start, end);
        // One editor column per detent (zoom-aware), one frame with SHIFT.
        const auto step = fine ? std::int64_t{1}
                               : std::max<std::int64_t>(
                                     1, static_cast<std::int64_t>(static_cast<double>(s.frames) / zoomX_ / kColumns));
        if (column0 == kColSelStart)
            start = std::clamp<std::int64_t>(start + detents * step, 0, end - 1);
        else
            end = std::clamp<std::int64_t>(end + detents * step, start + 1, s.frames);
        active_ = column0 == kColSelStart ? 0 : 2;
        setSelection(start, end);
        return true;
    }
    bool mayLeave(std::string_view) override
    {
        const auto* v = settings_.view();
        if (host_ == nullptr || v == nullptr || recording() || ((v->unsaved >> track()) & 1U) == 0)
            return true;
        host_->open("sampling.discard");
        return false;
    }

private:
    float param(std::string_view key) const
    {
        auto& values = host_->values();
        return values.spec(key) != nullptr ? values.get(key, host_->state().trackScope()) : 0.0f;
    }
    void setParam(std::string_view key, float v) const
    {
        auto& values = host_->values();
        if (values.spec(key) != nullptr)
            values.set(key, host_->state().trackScope(), v);
    }
    void selection(std::int64_t& start, std::int64_t& end) const
    {
        const auto s = sample();
        start = std::clamp<std::int64_t>(static_cast<std::int64_t>(param("playback.start")), 0,
                                         std::max<std::int64_t>(0, s.frames - 1));
        const auto len = static_cast<std::int64_t>(param("playback.length"));
        end = len > 0 ? std::min<std::int64_t>(s.frames, start + len) : s.frames;
        if (end <= start)
            end = s.frames;
    }
    void setSelection(std::int64_t start, std::int64_t end)
    {
        setParam("playback.start", static_cast<float>(start));
        setParam("playback.loopStart", static_cast<float>(start));
        setParam("playback.length", static_cast<float>(end - start));
    }
    WaveformModel editorModel() const
    {
        WaveformModel m;
        const auto s = sample();
        m.colour = theme::trackColour(padColour(*host_, track() + 1));
        m.overview = s.empty() ? nullptr : s.overview;
        m.frames = s.frames;
        m.gridCount = 0;
        std::int64_t start = 0, end = 0;
        if (! s.empty())
            selection(start, end);
        m.start = m.loopStart = start;
        m.end = end;
        m.activeCursor = -1;
        m.zoomX = zoomX_;
        m.zoomCentre = centre_;
        m.twoTone = (host_->state().waveformStyle == 0);
        return m;
    }
    float zoomLevel(const WaveformModel& m) const noexcept
    {
        const double maxZoom = std::max(2.0, static_cast<double>(m.frames) / static_cast<double>(kPlotW));
        return static_cast<float>(std::log2(zoomX_) / std::log2(maxZoom));
    }
    void zoom(int detents)
    {
        const auto m = editorModel();
        if (m.frames <= 0)
            return;
        const double maxZoom = std::max(1.0, static_cast<double>(m.frames) / static_cast<double>(kPlotW));
        zoomX_ = std::clamp(zoomX_ * std::pow(2.0, detents / 2.0), 1.0, maxZoom);
        centre_ = static_cast<double>(active_ == 2 ? m.end : m.start) / static_cast<double>(m.frames);
    }
    bool quantized() const { return asInt(settings_.get(kSmpQuantize)) > 0; }
    int busyTrack() const noexcept
    {
        const auto* hb = hub();
        if (hb == nullptr)
            return -1;
        const auto& s = hb->status;
        const auto st = static_cast<RecState>(s.state.load(std::memory_order_acquire));
        if ((st != RecState::Standby && st != RecState::Recording) ||
            s.takeScene.load(std::memory_order_relaxed) != scene())
            return -1;
        return s.takeTrack.load(std::memory_order_relaxed) & (base::kTracks - 1);
    }
    bool padHit(int pad)
    {
        if (host_->state().padMuteView != UiState::PadMuteView::None)
        {
            const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
            host_->command({solo ? "track.toggleSolo" : "track.toggleMute", pad});
            return true;
        }
        if (host_->state().shift)
            return false;
        const int busy = busyTrack();
        if (busy == pad)
        {
            host_->command({"sampling.drop", pad, scene(), 0});
            host_->showToast("Take dropped");
            return true;
        }
        if (busy >= 0)
        {
            host_->selectTrack(busy + 1); // a take keeps its track on screen; REC or its own pad ends it
            return true;
        }
        if (track() != pad)
            host_->selectTrack(pad + 1);
        host_->command({"sampling.record", pad, scene(), 0}); // a refusal is the session's toast
        return true;
    }
    void toggleRec()
    {
        if (recording())
            host_->command({"sampling.stop", track(), scene(), 0});
        else
            host_->command({"sampling.record", track(), scene(), 0});
    }
    static double spanFrames(const base::capture::CaptureHub& hb, std::int64_t elapsed) noexcept
    {
        const auto& s = hb.status;
        const int bars = s.takeBars.load(std::memory_order_relaxed);
        const double bpm = static_cast<double>(std::max(20.0f, s.takeBpm.load(std::memory_order_relaxed)));
        if (bars > 0)
            return bars * 4.0 * 60.0 / bpm * hb.sampleRate;
        double span = 4.0 * hb.sampleRate;
        while (static_cast<double>(elapsed) > span)
            span *= 2;
        return span;
    }
    // The growing take (incremental): the ring frames written since the last frame are folded into the buckets.
    void grow(RecState rs) const
    {
        const auto* hb = hub();
        if (hb == nullptr)
            return;
        const auto& s = hb->status;
        const auto seq = s.takeSeq.load(std::memory_order_relaxed);
        const auto start = s.takeStart.load(std::memory_order_acquire);
        if (seq != seq_ || rs == RecState::Standby || start < 0)
        {
            seq_ = seq;
            filled_ = 0;
            folded_ = -1;
            lo_.fill(0);
            hi_.fill(0);
            span_ = 0;
            if (rs == RecState::Standby || start < 0)
                return;
        }
        const auto head = hb->ring.head();
        const auto endFrame = s.takeEnd.load(std::memory_order_relaxed);
        const auto to = endFrame >= 0 ? std::min(head, endFrame) : head;
        const double span = spanFrames(*hb, to - start);
        if (span_ > 0 && span > span_) // the editor doubled: merge the buckets pairwise
            for (int i = 0; i < kColumns; ++i)
            {
                const int a = 2 * i, b = 2 * i + 1;
                const auto ia = static_cast<std::size_t>(a), ib = static_cast<std::size_t>(b);
                lo_[static_cast<std::size_t>(i)] =
                    a < kColumns ? std::min(lo_[ia], b < kColumns ? lo_[ib] : 0.0f) : 0.0f;
                hi_[static_cast<std::size_t>(i)] =
                    a < kColumns ? std::max(hi_[ia], b < kColumns ? hi_[ib] : 0.0f) : 0.0f;
            }
        span_ = span;
        const double fpc = span / kColumns;
        std::int64_t from = std::max<std::int64_t>({folded_ < 0 ? start : folded_, hb->ring.oldest(), start});
        while (from < to)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(static_cast<std::int64_t>(l_.size()), to - from));
            if (! hb->ring.read(from, n, l_.data(), r_.data()))
                break;
            for (int k = 0; k < n; ++k)
            {
                const int col = static_cast<int>(static_cast<double>(from + k - start) / fpc);
                if (col < 0 || col >= kColumns)
                    continue;
                auto& lo = lo_[static_cast<std::size_t>(col)];
                auto& hi = hi_[static_cast<std::size_t>(col)];
                lo = std::min({lo, l_[static_cast<std::size_t>(k)], r_[static_cast<std::size_t>(k)]});
                hi = std::max({hi, l_[static_cast<std::size_t>(k)], r_[static_cast<std::size_t>(k)]});
            }
            from += n;
        }
        folded_ = from;
        filled_ = std::clamp(static_cast<int>(static_cast<double>(from - start) / fpc), 0, kColumns);
    }
    void drawRecording(DrawList& dl, const UiContext& ctx, RecState rs) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const auto x = kEditor.x, y = kEditor.y, w = kEditor.w, h = kEditor.h;
        dl.fill(kEditor, p.surface1, rad);
        dl.stroke(kEditor, p.borderStrong, ctx.style.outlineWidth, rad);
        constexpr int kBarLines = 8;
        for (int b = 1; b < kBarLines; ++b)
        {
            const float bx = kPlotX + kPlotW * static_cast<float>(b) / kBarLines;
            dl.fill({bx - 0.5f, y + 8, 1, h - 16}, b == kBarLines / 2 ? p.borderStrong : p.border);
        }
        const auto* hb = hub();
        const auto colour = theme::trackColour(padColour(*host_, track() + 1));
        const int bars = hb != nullptr ? hb->status.takeBars.load(std::memory_order_relaxed) : 0;
        if (rs == RecState::Recording && hb != nullptr && span_ > 0)
        {
            const float cy = y + 32 + (h - 64) / 2, half = (h - 64) / 2 * 0.92f;
            for (int i = 0; i < filled_; ++i)
            {
                const float xx = kPlotX + 3.0f * static_cast<float>(i) + 1.5f;
                const float top = cy - std::min(1.0f, hi_[static_cast<std::size_t>(i)]) * half;
                const float bottom = cy - std::max(-1.0f, lo_[static_cast<std::size_t>(i)]) * half;
                dl.fill({xx - 0.9f, top, 1.8f, std::max(1.0f, bottom - top)}, colour);
            }
            draw::hline(dl, kPlotX, kPlotX + 3.0f * static_cast<float>(filled_), cy, p.border);
            const auto start = hb->status.takeStart.load(std::memory_order_relaxed);
            const auto elapsed = std::max<std::int64_t>(0, hb->ring.head() - start);
            const float hx = kPlotX + kPlotW * static_cast<float>(std::min(1.0, static_cast<double>(elapsed) / span_));
            dl.fill({hx - 1, y + 8, 2, h - 16}, p.rec); // the write head
            const double sec = static_cast<double>(elapsed) / hb->sampleRate;
            const int minutes = static_cast<int>(sec / 60);
            if (bars > 0)
                std::snprintf(chip_.data(), chip_.size(), "\xE2\x97\x8F REC  %d:%06.3f / %d BAR%s", minutes,
                              sec - minutes * 60, bars, bars == 1 ? "" : "S");
            else
                std::snprintf(chip_.data(), chip_.size(), "\xE2\x97\x8F REC  %d:%06.3f", minutes, sec - minutes * 60);
        }
        else if (hb != nullptr && hb->status.takeQuantize.load(std::memory_order_relaxed) > 0)
        {
            // REC QUANTIZE: the engine's countdown to the boundary, in whole beats (stopped: the take starts at PLAY).
            const float left = hb->status.startInBeats.load(std::memory_order_relaxed);
            const int n = std::max(1, static_cast<int>(std::ceil(left - 1e-3f)));
            if (left < 0.0f)
                std::snprintf(chip_.data(), chip_.size(), "WAITING FOR PLAY");
            else
                std::snprintf(chip_.data(), chip_.size(), "STARTS IN %d BEAT%s", n, n == 1 ? "" : "S");
        }
        else
            std::snprintf(chip_.data(), chip_.size(), "%s",
                          asInt(settings_.get(kSmpThreshold)) >= 42 ? "WAITING FOR PLAY" : "WAITING FOR THRESHOLD");
        std::snprintf(hint_.data(), hint_.size(), "PAD %d AGAIN DROPS THE TAKE \xC2\xB7 REC STOPS IT", track() + 1);
        dl.text(x + 16, y + h - 20, Align::Left, TextStyleId::Caption, p.text2, hint_.data());
        if (bars > 0)
        {
            dl.fill({x + w - 12, y + 8, 4, h - 16}, theme::withOpacity(p.rec, 0.6f));
            std::snprintf(end_.data(), end_.size(), "END \xC2\xB7 REC LENGTH %d BAR%s", bars, bars == 1 ? "" : "S");
            dl.text(x + w - 16, y + h - 20, Align::Right, TextStyleId::Caption, p.text2, end_.data());
        }
        const RectF recChip{x + 16, y + 16, 248, 32};
        dl.fill(recChip, p.surface3, rad);
        dl.stroke(recChip, p.rec, ctx.style.outlineWidth, rad);
        dl.text(x + 32, y + 32, Align::Left, TextStyleId::Label, p.rec, chip_.data());
    }
    bool touchAt(const hal::ControlEvent& e)
    {
        const float x = touch::x(e), y = touch::y(e);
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
        if (e.value == touch::kDown && host_->state().padMuteView != UiState::PadMuteView::None &&
            contains(kEditor, x, y))
        {
            const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
            host_->command({solo ? "track.toggleSolo" : "track.toggleMute", track()});
            return true;
        }
        if (e.value == touch::kDown && contains(chipRect_, x, y)) // SOURCE: fixed while a take records (SMP-001)
        {
            if (! recording())
                host_->open(popups::kSamplingSourcePopup);
            return true;
        }
        if (e.value == touch::kDown && ! recording())
        {
            const auto* v = settings_.view();
            if (v != nullptr && v->takeCount > 1 && takeRect_.w > 0 && contains(hitArea(takeRect_), x, y))
            {
                const int nextIdx = (std::max(-1, v->activeTake) + 1) % v->takeCount;
                host_->command({"sampling.selectTake", nextIdx, 0, 0});
                return true;
            }
            if (v != nullptr && v->canAutoProcess)
            {
                if (autoTrimRect_.w > 0 && contains(hitArea(autoTrimRect_), x, y))
                    return host_->command({"sampling.autoTrim", 0, 0, 0}), true;
                if (normalizeRect_.w > 0 && contains(hitArea(normalizeRect_), x, y))
                    return host_->command({"sampling.autoNormalize", 0, 0, 0}), true;
                if (zeroCrossRect_.w > 0 && contains(hitArea(zeroCrossRect_), x, y))
                    return host_->command({"sampling.zeroCross", 0, 0, 0}), true;
            }
        }
        const auto m = editorModel();
        const RectF plot{kPlotX, kEditor.y, kPlotW, kEditor.h};
        if (e.value == touch::kDrag && ! recording() && m.frames > 0)
        {
            if (dragOverview_)
            {
                centre_ =
                    static_cast<double>(std::clamp((x - kOverview.x - 24.0f) / (kOverview.w - 48.0f), 0.0f, 1.0f));
                return true;
            }
            if (drag_ >= 0)
            {
                const auto res = markerPickup_.move(x, host_->state().shift);
                std::int64_t start = 0, end = 0;
                selection(start, end);
                if (res.valueChanged)
                {
                    const auto f =
                        std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(
                                                     dragWinStart_ + static_cast<double>(res.value01) * dragWinLen_)),
                                                 0, m.frames);
                    if (drag_ == 0)
                        start = std::clamp<std::int64_t>(f, 0, end - 1);
                    else
                        end = std::clamp<std::int64_t>(f, start + 1, m.frames);
                    setSelection(start, end);
                    publishSelOverlay(x, y, drag_, drag_ == 0 ? start : end, res, plot);
                }
                else if (res.phase == touch::GesturePhase::Catching)
                    publishSelOverlay(x, y, drag_, drag_ == 0 ? start : end, res, plot);
                return true;
            }
        }
        if (e.value == touch::kDown && ! recording() && m.frames > 0 && contains(kOverview, x, y))
        {
            dragOverview_ = true;
            drag_ = -1;
            centre_ = static_cast<double>(std::clamp((x - kOverview.x - 24.0f) / (kOverview.w - 48.0f), 0.0f, 1.0f));
            return true;
        }
        if (e.value != touch::kDown || ! contains(kEditor, x, y) || m.frames <= 0 || recording())
            return contains(kEditor, x, y);
        const float xs = WaveformEditor::xOf(m, plot, m.start), xe = WaveformEditor::xOf(m, plot, m.end);
        const bool top = y < kEditor.y + kEditor.h / 2;
        drag_ = -1;
        if (top && std::fabs(x - (xs + 12.0f)) < 28.0f)
            drag_ = active_ = 0;
        else if (! top && std::fabs(x - (xe - 12.0f)) < 28.0f)
            drag_ = 1, active_ = 2;
        else if (host_->state().shift)
            drag_ = active_ == 2 ? 1 : 0;
        if (drag_ >= 0)
        {
            dragWinStart_ = WaveformEditor::windowStart(m);
            dragWinLen_ = std::max(1.0, WaveformEditor::windowLength(m));
            const std::int64_t curFrame = drag_ == 0 ? m.start : m.end;
            const float curNorm =
                static_cast<float>(std::clamp((static_cast<double>(curFrame) - dragWinStart_) / dragWinLen_, 0.0, 1.0));
            const auto res = markerPickup_.begin(x, curNorm, plot.x, plot.right(), false, host_->touchPickupMode(),
                                                 host_->state().shift);
            if (res.valueChanged)
            {
                std::int64_t start = 0, end = 0;
                selection(start, end);
                const auto f =
                    std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(
                                                 dragWinStart_ + static_cast<double>(res.value01) * dragWinLen_)),
                                             0, m.frames);
                if (drag_ == 0)
                    start = std::clamp<std::int64_t>(f, 0, end - 1);
                else
                    end = std::clamp<std::int64_t>(f, start + 1, m.frames);
                setSelection(start, end);
                publishSelOverlay(x, y, drag_, drag_ == 0 ? start : end, res, plot);
            }
        }
        return true;
    }
    void publishSelOverlay(float x, float y, int which, std::int64_t frame, const touch::PickupResult& res,
                           RectF plot) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        ov.ghostValue01 = markerPickup_.startValue01();
        ov.catchDir = markerPickup_.catchDirection();
        ov.targetRect = plot;
        const auto s = sample();
        const double rate = s.sampleRate > 0.0 ? s.sampleRate : 44100.0;
        char val[32]{};
        std::snprintf(val, sizeof val, "%lld (%.0fms)", static_cast<long long>(frame),
                      static_cast<double>(frame) * 1000.0 / rate);
        ov.setText(which == 0 ? "SEL START" : "SEL END", val);
        host_->setTouchOverlay(ov);
    }
    ScreenHost* host_;
    smp::Settings settings_;
    touch::TouchPickup1D markerPickup_{};
    bool dragOverview_ = false;
    double dragWinStart_ = 0.0, dragWinLen_ = 1.0;
    double zoomX_ = 1, centre_ = 0.5;
    int drag_ = -1, active_ = 0;
    mutable smp::InputLevel input_{};
    mutable RectF chipRect_{}, autoTrimRect_{}, normalizeRect_{}, zeroCrossRect_{}, takeRect_{};
    mutable std::array<char, 48> device_{};
    mutable std::array<std::array<char, 32>, 6> text_{}; // lint-ok: one per strip column
    mutable std::array<char, 48> chip_{}, end_{}, hint_{};
    mutable std::array<char, 24> takeText_{};
    mutable std::array<float, kColumns> lo_{}, hi_{};
    mutable std::array<float, 1024> l_{}, r_{};
    mutable std::uint32_t seq_ = 0;
    mutable std::int64_t folded_ = -1;
    mutable double span_ = 0;
    mutable int filled_ = 0;
    mutable UiState::PadMuteView drawnPadMuteView_{UiState::PadMuteView::None};
};

std::unique_ptr<Widget> makeSamplingEdit(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SamplingEdit>(a);
}

constexpr RailItemSpec kRail[] = {{RailItemSpec::Kind::Toggle, "REC"},
                                  {RailItemSpec::Kind::Toggle, "SOFT LIMITER", {}, "project.softLimiter"},
                                  {RailItemSpec::Kind::Button, "EDIT"},
                                  {RailItemSpec::Kind::Button, "SAVE CHANGES"}};
} // namespace

void registerSamplingEdit(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SamplingEditor", &makeSamplingEdit);
    screens.add(ScreenSpec{.id = "sampling.edit",
                           .title = "SAMPLING/EDIT",
                           .parent = "track.menu",
                           .body = BodyTemplate::RailMeterContent,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = kRail,
                           .bodyComponent = "SamplingEditor",
                           .strip = {"SAMPLING/EDIT",
                                     {"sampling.source", "sampling.threshold", "sampling.length", "sampling.quantize",
                                      "sampling.selStart", "sampling.selEnd"}}});
}
} // namespace gui::screens
