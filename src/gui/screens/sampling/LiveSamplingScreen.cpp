// LIVE SAMPLING (07-ui-design/screens/sampling.md "LIVE SAMPLING", UID-785…789; SMP-020…027; v1
// ui/screens/livesampling/LiveSamplingScreen.cpp). Screen id `sampling.live`, parent TRACK MENU, the SAMPLING/EDIT
// geometry (rail · INPUT meter · editor · overview), SCENE | PATTERN enabled (live sampling follows pattern changes).
//   - Rail (compact, five items): REC (Rec Toggle: off / armed blinking — starts at the next pattern-quantize
//     boundary — / recording), SOURCE (the sampler's input: the side's tag and the source; opens the SOURCE picker,
//     gui/popups/SourcePicker.h, not while a take records), SOFT LIMITER, UNLOAD (the take leaves the track,
//     undoable), SAVE (the take to SAVE TO; disabled with no take).
//   - The RingView (gui/widgets/RingView.h: 6 bars back, 2 forward of NOW at 75 %, bar lines, the pending take
//     region, the countdown chip) and the TakeStrip (LAST TAKE, its window offset by NUDGE, `NUDGE +12 ms`).
//   - Knobs TRACK (live.track, the selected track on entry; SHIFT + knob 1 = SOURCE, SAMPLING/EDIT's, as the
//     sub-readout), REC LENGTH, LOOP AFTER REC, NUDGE (shown in ms, one 64-frame step per detent, one frame with
//     SHIFT; the take window follows live, SMP-024), SAVE TO, MONITOR LEVEL (project.monitorVolume).
//   - An `UNSAVED TAKE` badge (top right of the ring view) stays until the take is saved (UID-789).
// While the screen is open live mode and the input monitor are on (`live.screen`); both go off when it closes. The
// REC key arms / disarms like the rail item. The sampler is the app's (the "sampling" view, sampling/Commands.md).
#include "gui/screens/sampling/SamplingParts.h"

#include "gui/popups/SourceButton.h"
#include "gui/popups/SourcePicker.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/RingView.h"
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
using smp::LiveState;

constexpr int kRailRec = 0, kRailSource = 1, kRailLimiter = 2, kRailUnload = 3, kRailSave = 4;
constexpr int kColTrack = 0;
constexpr float kLiveBars[] = {0.25f, 0.5f, 1, 2, 4, 8}; // live.length

class LiveSampling final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit LiveSampling(const BodyArgs& a) : host_(a.host), settings_(a.host)
    {
        if (host_ == nullptr)
            return;
        settings_.set(kLiveTrack, static_cast<float>(track0()));
        host_->command({"live.screen", 1, 0, 0}); // live mode + the input monitor on
    }
    ~LiveSampling() override
    {
        if (host_ != nullptr)
            host_->command({"live.screen", 0, 0, 0});
    }
    RectF bounds() const noexcept override { return {192, L::contentTop, 1072, L::contentH}; }

    int scene() const noexcept { return host_->state().activeScene(); }
    int track0() const noexcept { return (host_->state().selectedTrack - 1) & (base::kTracks - 1); }
    int target() const { return static_cast<int>(std::lround(settings_.get(kLiveTrack))) & (base::kTracks - 1); }
    const base::capture::CaptureHub* hub() const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr ? v->hub : nullptr;
    }
    LiveState liveState() const noexcept
    {
        const auto* hb = hub();
        return hb != nullptr ? static_cast<LiveState>(hb->status.liveState.load(std::memory_order_acquire))
                             : LiveState::Idle;
    }
    bool hasTake() const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr && v->liveTrack >= 0;
    }
    bool canOverdub() const noexcept
    {
        const auto* v = settings_.view();
        if (v == nullptr || v->liveTrack < 0 || v->liveRetro)
            return false;
        const auto ls = liveState();
        return ls == LiveState::Looping || ls == LiveState::LoopPending || ls == LiveState::Done ||
               ls == LiveState::Overdub;
    }
    bool canUndoLayer() const noexcept
    {
        const auto* v = settings_.view();
        return v != nullptr && v->liveUndoCount > 0 && liveState() != LiveState::Overdub;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        retroRect_ = {};
        overdubRect_ = {};
        undoRect_ = {};
        const auto& p = ctx.palette;
        drawnPadMuteView_ = host_->state().padMuteView;
        const auto ls = liveState();
        host_->state().samplerRec = ls == LiveState::Recording || ls == LiveState::Overdub ||
                                    (ls == LiveState::Armed && std::fmod(ctx.nowMs, 1000.0) < 500.0);
        const auto* hb = hub();
        input_.update(hb, ctx.nowMs);
        smp::drawInputMeter(dl, ctx, input_, -120.0f);
        // The ring view: the hub's ring and live status, the transport's tempo and position.
        const auto* v = settings_.view();
        LiveSamplingFeed f;
        f.ring = hb != nullptr ? &hb->ring : nullptr;
        f.sampleRate = hb != nullptr ? hb->sampleRate : 44100.0;
        f.bpm = v != nullptr && v->bpm > 0 ? v->bpm : 120.0;
        f.ppq = v != nullptr ? v->ppq : 0.0;
        f.playing = (v != nullptr && v->playing) || host_->state().playing;
        f.state = static_cast<int>(ls);
        if (hb != nullptr)
        {
            const auto& s = hb->status;
            f.takeStart = s.liveStart.load(std::memory_order_relaxed);
            f.takeLength = s.liveLength.load(std::memory_order_relaxed);
        }
        const int lengthIndex = std::clamp(static_cast<int>(std::lround(settings_.get(kLiveLength))), 0, 5);
        f.bars = kLiveBars[lengthIndex];
        f.colour = theme::trackColour(padColour(*host_, target() + 1));
        f.twoTone = (host_->state().waveformStyle == 0);
        ring_.setFeed(f);
        ring_.update();
        ring_.build(dl, ctx);
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        if (v != nullptr && v->liveUnsaved)
        {
            constexpr RectF badge{RingView::kRect.x + RingView::kRect.w - 132.0f, RingView::kRect.y + 12.0f, 120.0f,
                                  24.0f};
            static_assert(L::onGrid(badge));
            dl.fill(badge, theme::withOpacity(p.warn, 0.16f), rad);
            dl.stroke(badge, p.warn, ctx.style.outlineWidth, rad);
            dl.text(badge.x + badge.w / 2, badge.y + 12, Align::Centre, TextStyleId::Caption, p.warn, "UNSAVED TAKE");
        }
        if (v != nullptr && (v->liveRetro || ls == LiveState::Overdub || v->liveOverdub || v->liveUndoCount > 0))
        {
            constexpr float kPillY = RingView::kRect.y + 44, kPillH = 24, kGap = 8;
            float right = RingView::kRect.right() - 12;
            auto drawPill =
                [&](float w, std::uint32_t bg, std::uint32_t border, std::uint32_t ink, std::string_view label)
            {
                const RectF r{right - w, kPillY, w, kPillH};
                dl.fill(r, bg, rad);
                dl.stroke(r, border, ctx.style.outlineWidth, rad);
                dl.text(r.x + r.w / 2, r.y + r.h / 2, Align::Centre, TextStyleId::Caption, ink, label);
                right = r.x - kGap;
                return r;
            };
            if (v->liveUndoCount > 0)
            {
                const bool enabled = ls != LiveState::Overdub;
                const int n = std::snprintf(undoText_.data(), undoText_.size(), "UNDO x%d", v->liveUndoCount);
                const std::string_view label{undoText_.data(), static_cast<std::size_t>(std::max(0, n))};
                undoRect_ = drawPill(96, enabled ? p.surface3 : p.surface2, enabled ? p.borderStrong : p.border,
                                     enabled ? p.text1 : p.text3, label);
            }
            if (ls == LiveState::Overdub || v->liveOverdub)
            {
                const bool active = ls == LiveState::Overdub;
                overdubRect_ = drawPill(92, theme::withOpacity(p.rec, active ? 0.24f : 0.14f),
                                        active ? p.rec : theme::withOpacity(p.rec, 0.55f), p.rec, "OVERDUB");
            }
            if (v->liveRetro)
                retroRect_ = drawPill(76, theme::withOpacity(p.accent, 0.18f), p.accent, p.accent, "RETRO");
        }
        TakeStrip::draw(dl, ctx, takeModel(f));
        WaveformEditor::drawZoomGauge(dl, ctx, WaveformEditor::kGaugeX, WaveformEditor::kGaugeY, 0);
        if (drawnPadMuteView_ != UiState::PadMuteView::None)
            dl.stroke(RingView::kRect, drawnPadMuteView_ == UiState::PadMuteView::Solo ? p.warn : p.accent, 2.0f, 0.0f);
    }
    bool dirty(double) const override
    {
        return hub() != nullptr || (host_ != nullptr && host_->state().padMuteView != drawnPadMuteView_);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Rec && e.kind == Kind::Press)
        {
            if (host_->state().shift)
                toggleShiftRec();
            else
                toggleRec();
            return true;
        }
        if (e.control == hal::Control::ExtUndo && e.kind == Kind::Press)
        {
            if (canUndoLayer())
            {
                undoLayer();
                return true;
            }
            return false;
        }
        if (hal::isPad(e.control) && e.kind == Kind::Press && host_->state().padMuteView != UiState::PadMuteView::None)
        {
            const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
            host_->command({solo ? "track.toggleSolo" : "track.toggleMute", hal::indexOf(e.control) - 1});
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e);
        return false; // the rotary walks the rail
    }

    // --- RailOwner ---------------------------------------------------------------------------------------------------
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        switch (index)
        {
        case kRailRec:
            if (host_->state().shift)
                toggleShiftRec();
            else
                toggleRec();
            return true;
        case kRailSource: // fixed while a take records (SMP-001)
            if (const auto ls = liveState(); ls != LiveState::Recording && ls != LiveState::Overdub)
                popups::openSourcePicker(*host_, popups::samplingSourceRequest(*host_, "LIVE SAMPLING SOURCE"));
            return true;
        case kRailUnload:
            if (host_->state().shift && canUndoLayer())
            {
                undoLayer();
                return true;
            }
            if (const auto* v = settings_.view(); v != nullptr && v->liveTrack >= 0) // hasTake()
            {
                host_->command({"live.unload", scene(), v->liveTrack, 0});
                host_->showToast("Take unloaded");
            }
            return true;
        case kRailSave: // to SAVE TO; the session toasts "Saved to Recordings/" or the failure
            if (hasTake())
                host_->command({"live.save", static_cast<int>(std::lround(settings_.get(kLiveSaveTo))), 0, 0});
            return true;
        default:
            return false;
        }
    }
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ == nullptr)
            return;
        if (index == kRailLimiter)
            st.onColour = theme::palette(host_->state().dark).warn;
        else if (index == kRailUnload || index == kRailSave)
            st.disabled = ! hasTake();
        else if (index == kRailSource)
        {
            const auto ls = liveState();
            st.disabled = ls == LiveState::Recording || ls == LiveState::Overdub;
        }
    }
    bool railDraw(int index, const RailItemSpec&, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        if (index == kRailSource)
        {
            const int code = static_cast<int>(std::lround(settings_.get(kSmpSource)));
            const popups::SourceButtonModel m{code, popups::SourceUse::Sampling, smp::sourcePresent(*host_, code),
                                              ! st.disabled, st.focused};
            popups::drawSourceButton(dl, ctx, L::railItem(kRailSource, true), m);
            return true;
        }
        if (index != kRailRec)
            return false;
        const auto ls = liveState();
        smp::drawRecItem(dl, ctx, L::railItem(kRailRec, true),
                         ls == LiveState::Recording || ls == LiveState::Overdub ? smp::RecLed::Recording
                         : ls == LiveState::Armed                               ? smp::RecLed::Standby
                                                                                : smp::RecLed::Off,
                         st.focused, ctx.nowMs);
        return true;
    }

    // --- StripOwner --------------------------------------------------------------------------------------------------
    const ColumnSpec* stripSpec(std::string_view key) const override { return smp::Settings::columnOf(key); }
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr || host_ == nullptr)
            return;
        const int k = smp::Settings::indexOf(c.spec);
        if (k < 0)
            return; // MONITOR LEVEL: the catalogue's
        c.value = settings_.get(k);
        auto& t = text_[static_cast<std::size_t>(column0)];
        int len = 0;
        if (k == kLiveNudge) // frames, shown in ms
        {
            const auto* h = hub();
            const double sr = h != nullptr ? h->sampleRate : 44100.0;
            len = std::snprintf(t.data(), t.size(), "%+.0f ms", static_cast<double>(c.value) / sr * 1000.0);
        }
        else
            len = c.spec->formatValue(c.value, t.data(), static_cast<int>(t.size()));
        c.valueText = {t.data(), static_cast<std::size_t>(std::max(0, len))};
        if (column0 == kColTrack)
        {
            // SOURCE (shared with SAMPLING/EDIT): SHIFT + knob 1 picks it; one the running device lacks reads "/!\".
            const float code = settings_.get(kSmpSource);
            std::array<char, 24> label{};
            const int n = smp::formatSource(nullptr, code, label.data(), static_cast<int>(label.size()));
            const bool present = smp::sourcePresent(*host_, static_cast<int>(std::lround(code)));
            const int m = std::snprintf(source_.data(), source_.size(), "%s%.*s", present ? "" : "/!\\ ",
                                        std::max(0, n), label.data());
            c.subReadout = {source_.data(), static_cast<std::size_t>(std::max(0, m))};
            c.stepped = true;
        }
    }
    long long stripSteps(int column0, const ColumnSpec&, bool) const override
    {
        return column0 == kColTrack ? 0 : -1; // TRACK one by one; NUDGE and the rest: the spec's acceleration
    }
    bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine) override
    {
        const int k = smp::Settings::indexOf(&spec);
        if (k < 0)
            return false;
        if (column0 == kColTrack)
        {
            if (host_->state().shift) // SHIFT + knob 1: the SOURCE, fixed while a take records (SMP-001)
            {
                if (const auto ls = liveState(); ls != LiveState::Recording && ls != LiveState::Overdub)
                {
                    const auto& source = smp::settingColumns()[kSmpSource];
                    settings_.set(kSmpSource, source.clamp(settings_.get(kSmpSource) + static_cast<float>(detents)));
                }
                return true;
            }
            settings_.set(kLiveTrack, static_cast<float>(std::clamp(target() + detents, 0, base::kTracks - 1)));
            return true;
        }
        settings_.set(k, spec.step(settings_.get(k), detents, fine));
        if (k == kLiveNudge) // SMP-024: the window slides, the loop follows
            host_->command({"live.nudge", static_cast<int>(std::lround(settings_.get(k))), 0, 0});
        return true;
    }

private:
    void toggleRec()
    {
        const auto ls = liveState();
        if (ls == LiveState::Armed || ls == LiveState::Recording || ls == LiveState::Overdub)
            host_->command({"live.disarm", scene(), target(), 0});
        else
            host_->command({"live.arm", scene(), target(), 0}); // a refusal is the session's toast
    }
    void toggleRetro()
    {
        const auto* v = settings_.view();
        const bool next = v == nullptr || ! v->liveRetro;
        host_->command({"live.retro", next ? 1 : 0, 0, 0});
    }
    void toggleOverdub()
    {
        const auto* v = settings_.view();
        if (v == nullptr || v->liveTrack < 0 || v->liveRetro)
            return;
        host_->command({"live.overdub", -1, scene(), v->liveTrack});
    }
    void toggleShiftRec()
    {
        if (canOverdub())
            toggleOverdub();
        else
            toggleRetro();
    }
    void undoLayer()
    {
        if (canUndoLayer())
            host_->command({"live.undoLayer", 0, 0, 0});
    }
    bool touchAt(const hal::ControlEvent& e)
    {
        if (e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (host_->state().padMuteView != UiState::PadMuteView::None && contains(RingView::kRect, x, y))
        {
            const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
            host_->command({solo ? "track.toggleSolo" : "track.toggleMute", target()});
            return true;
        }
        if (undoRect_.w > 0 && contains(hitArea(undoRect_), x, y))
        {
            undoLayer();
            return true;
        }
        if (overdubRect_.w > 0 && contains(hitArea(overdubRect_), x, y))
        {
            toggleOverdub();
            return true;
        }
        if (retroRect_.w > 0 && contains(hitArea(retroRect_), x, y))
        {
            toggleRetro();
            return true;
        }
        return false;
    }
    TakeStripModel takeModel(const LiveSamplingFeed& f) const
    {
        TakeStripModel m;
        m.colour = f.colour;
        const auto* hb = hub();
        if (hb == nullptr || f.takeStart < 0 || f.takeLength <= 0)
            return m;
        const double window = 8.0 * 4.0 * 60.0 / f.bpm * f.sampleRate;
        const auto now = ring_.nowFrame();
        m.hasTake = true;
        m.take0 = 1.0 - static_cast<double>(now - f.takeStart) / window;
        m.take1 = 1.0 - static_cast<double>(now - f.takeStart - f.takeLength) / window;
        const auto nudge = hb->status.liveNudge.load(std::memory_order_relaxed);
        m.nudge = static_cast<double>(nudge) / window;
        const int n = std::snprintf(caption_.data(), caption_.size(), "NUDGE %+.0f ms",
                                    static_cast<double>(nudge) / f.sampleRate * 1000.0);
        m.caption = {caption_.data(), static_cast<std::size_t>(std::max(0, n))};
        return m;
    }

    ScreenHost* host_;
    smp::Settings settings_;
    mutable RingView ring_;
    mutable smp::InputLevel input_{};
    mutable RectF retroRect_{}, overdubRect_{}, undoRect_{};
    mutable std::array<std::array<char, 24>, 6> text_{}; // lint-ok: one per strip column
    mutable std::array<char, 32> caption_{}, source_{}, undoText_{};
    mutable UiState::PadMuteView drawnPadMuteView_{UiState::PadMuteView::None};
};

std::unique_ptr<Widget> makeLiveSampling(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<LiveSampling>(a);
}

constexpr RailItemSpec kRail[] = {{RailItemSpec::Kind::Toggle, "REC"},
                                  {RailItemSpec::Kind::Button, "SOURCE"},
                                  {RailItemSpec::Kind::Toggle, "SOFT LIMITER", {}, "project.softLimiter"},
                                  {RailItemSpec::Kind::Button, "UNLOAD"},
                                  {RailItemSpec::Kind::Button, "SAVE"}};
} // namespace

void registerLiveSampling(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("RingView", &makeLiveSampling);
    screens.add(ScreenSpec{.id = "sampling.live",
                           .title = "LIVE SAMPLING",
                           .parent = "track.menu",
                           .body = BodyTemplate::RailMeterContent,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = kRail,
                           .bodyComponent = "RingView",
                           .strip = {"LIVE SAMPLING",
                                     {"live.track", "live.length", "live.loopAfterRec", "live.nudge", "live.saveTo",
                                      "project.monitorVolume"}}});
}
} // namespace gui::screens
