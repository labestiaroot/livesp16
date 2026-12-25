// AMP ENVELOPE (07-ui-design/screens/amp-envelope-lfo.md; UI-230…234; design ids UID-725…). Template rail+content,
// context bar trackContext. EnvelopeEditor over the graph panel; rail slot 1 empty (reserved for PRESET, ENV-012 P2),
// SETTING (slot 2, opens the SETTING popup: Hold, Attack Curve, Release Curve, Sync, Retrigger, Velocity Sens, Bypass)
// and SYNC (slot 3, env.sync): the shell's rail with a hole at slot 1 (ui/shell/RailOwner.h), SETTING runs this
// screen's popup (railActivate). Strip: ATTACK, DECAY, SUSTAIN, RELEASE, VELOCITY, TRIGGER MODE. Times come from the
// model's envSeconds/envSecondsExact (params/Display.h) (display index 0–127, 128 = INFINITY). The time window
// auto-fits so the release ends at ≈ 85 % on entry / scene or track change; with UTILITY › AMP ENV AUTO ZOOM ON it also
// re-fits 600 ms after the last change (never during a drag: the axis is frozen from touch down to up), animated
// `base`; OFF (the default) it stays and only widens at once when the envelope outgrows it. The rotary moves the active
// handle A → D → S → R; push opens SETTING; dragging A / D / S / R edits ATTACK+VELOCITY / DECAY+SUSTAIN / SUSTAIN (or
// HOLD in AHR mode) / RELEASE (past the right end = INF for R or AHR H). UID-726…731: with SYNC the time axis is
// labelled in note values (UID-728), and a playhead dot rides the envelope of the track's last trigger
// (amp-envelope-lfo.md "Playing"). The graph widget is the complete EnvelopeEditor (no separate `EnvelopeGraph`).
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/Toggle.h"

#include "params/Display.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace env = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;
constexpr double kRefitMs = 600; // amp-envelope-lfo.md: re-fit 600 ms after the last change
constexpr int kRailSetting = 1;  // rail: hole (PRESET, P2) · SETTING · SYNC

// PR-D2 D-12/D-13: Centered floating modal (activeModalRect {88,120,1104,544} above KnobStrip; inner
// {104,188,1072,464}).
constexpr RectF kModalInner{104, 188, 1072, 464};
constexpr RectF kModalGraph{280, 188, 896, 464};
constexpr RectF modalRailItem(int index) noexcept
{
    return {104.0f, 188.0f + 120.0f * static_cast<float>(index), 160.0f, 104.0f};
}
static_assert(L::onGrid(kModalInner) && L::onGrid(kModalGraph) && L::onGrid(modalRailItem(0)) &&
              L::onGrid(modalRailItem(2)));

class AmpEnvelopeBody final : public Widget, public RailOwner
{
public:
    explicit AmpEnvelopeBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~AmpEnvelopeBody() override
    {
        if (host_ != nullptr && (pickup_.active() || pickupX_.active() || pickupY_.active()))
            host_->clearTouchOverlay();
    }
    RectF bounds() const noexcept override { return kModalInner; }

    EnvelopeModel model(double nowMs) const
    {
        EnvelopeModel m;
        if (host_ == nullptr)
            return m;
        auto& sh = *host_;
        const int t = host_->state().selectedTrack;
        m = shapeOf([&](std::string_view id, float fallback) { return trackParam(sh, id, t, fallback); });
        m.colour = theme::trackColour(padColour(sh, t));
        m.gate = trackFlag(sh, "track.triggerMode", t);
        m.activeHandle = active_;
        m.bpm = static_cast<float>(std::max(20.0, std::strtod(host_->state().bpm.text, nullptr)));
        // Playing: the dot rides the envelope of the track's last trigger as the shell's feeds saw it
        // (EngineFeeds::lastHitMs; a UI frame late at most), until the release ends (or the window, at INFINITY).
        const double hit =
            std::max(sh.feeds().lastHitMs(t),
                     sh.state().tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].lastHitMs);
        const float since = static_cast<float>((nowMs - hit) / 1000.0);
        const float end = (m.releaseInf || (! m.isAdsrActive() && m.holdInf)) ? 1e9f : EnvelopeEditor::releaseEndS(m);
        m.playheadS = hit > 0 && since >= 0 && since <= end && since <= window_ ? since : -1;
        playing_ = m.playheadS >= 0;
        // Step hold: the locked shape (UID-166).
        if (host_->state().stepHeld > 0)
        {
            bool any = false;
            ghost_ = shapeOf(
                [&](std::string_view id, float fallback)
                {
                    if (sh.values().spec(id) == nullptr)
                        return fallback;
                    float v = 0;
                    if (sh.values().lockOf(id, sh.state().trackScope(), sh.state().heldPatternStep(), v))
                    {
                        any = true;
                        return v;
                    }
                    return trackParam(sh, id, t, fallback);
                });
            if (any)
                m.lockGhost = &ghost_;
        }
        // Window: fitted; re-fitted kRefitMs after the last change, animated over motion.base.
        const float values[kTrackedValues] = {m.attackS,   m.holdS,    static_cast<float>(m.decayS),
                                              m.sustain01, m.releaseS, m.holdInf ? 1.0f : (m.releaseInf ? 2.0f : 0.0f)};
        bool changed = false;
        for (int k = 0; k < kTrackedValues; ++k)
            if (values[k] != last_[k])
            {
                changed = true;
                last_[k] = values[k];
            }
        if (changed)
        {
            changedAtMs_ = nowMs;
            if (window_ <= 0)
                window_ = from_ = to_ = EnvelopeEditor::fitWindow(m);
        }
        const float fit = EnvelopeEditor::fitWindow(m);
        const int curScene = host_->state().activeScene();
        const int curTrack = host_->state().selectedTrack;
        if (curScene != fitScene_ || curTrack != fitTrack_) // another scene or track: its own fit at once
        {
            fitScene_ = curScene;
            fitTrack_ = curTrack;
            window_ = from_ = to_ = fit;
        }
        // UTILITY › AMP ENV AUTO ZOOM ON (v1's ui.envAutoZoom setting: read when the app's ParamSource knows it)
        if (host_->values().spec("ui.envAutoZoom") != nullptr && host_->values().get("ui.envAutoZoom", 0) >= 0.5f)
        {
            if (drag_ < 0 && fit != to_ && nowMs - changedAtMs_ >= kRefitMs) // never re-fit under a dragging finger
            {
                from_ = window_;
                to_ = fit;
                animFromMs_ = nowMs;
            }
        }
        else if (drag_ < 0 && fit > to_) // OFF (default): the axis stays; it only widens, at once, when outgrown
            window_ = from_ = to_ = fit;
        const float e =
            theme::ease(theme::progress(nowMs, animFromMs_, host_->state().reduceMotion ? 0 : tk::motionBaseMs));
        window_ = from_ + (to_ - from_) * e;
        m.windowS = window_;
        return m;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        const auto m = model(ctx.nowMs);
        EnvelopeEditor::draw(dl, ctx, m, kModalGraph);
        char ctxBuf[16]{}; // lint-ok: formatted "R%02d T%02d" stack buffer
        const int rack = std::clamp(host_->state().activeScene() + 1, 1, 99);
        const int trk = std::clamp(host_->state().selectedTrack, 1, 99);
        std::snprintf(ctxBuf, sizeof ctxBuf, "R%02d T%02d", rack, trk);
        dl.text(kModalGraph.right() - 32.0f, kModalGraph.y + 10.0f, Align::Right, TextStyleId::Caption,
                ctx.palette.text2, ctxBuf);
    }

    // The rotary moves the active handle; SHIFT + push gives the rail (SETTING · SYNC) the focus and turning past SYNC
    // returns it here (Shell).
    bool railFocusEnter(int) override { return true; }
    bool railRect(int index, const RailItemSpec&, RectF& rect) const override
    {
        rect = modalRailItem(index);
        return true;
    }
    bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        const auto r = modalRailItem(index);
        if (item.kind == RailItemSpec::Kind::Toggle)
            Toggle::draw(dl, ctx, r, {item.label, st.on, st.disabled, st.pressed, st.focused, st.onColour});
        else
            Button::draw(dl, ctx, r, {item.label, ButtonStyle::Plain, st.disabled, st.pressed, st.focused});
        return true;
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (index != kRailSetting || host_ == nullptr)
            return false; // SYNC: the shell toggles env.sync
        openSetting();
        return true;
    }

    bool dirty(double nowMs) const override
    {
        return nowMs - changedAtMs_ < kRefitMs + tk::motionBaseMs + 40 || window_ != to_ || playing_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            active_ = std::clamp(active_ + (e.value > 0 ? 1 : -1), 0, EnvelopeEditor::kHandleCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            openSetting();
            return true;
        }
        if (! touch::isTouch(e))
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (drag_ >= 0)
                changedAtMs_ = ctx.nowMs; // the axis re-fits kRefitMs after the finger lifts
            if (drag_ >= 0 || pickup_.active() || pickupX_.active() || pickupY_.active())
            {
                pickup_.end();
                pickupX_.end();
                pickupY_.end();
                host_->clearTouchOverlay();
            }
            drag_ = -1;
            splitCatch_ = false;
            return true;
        }
        const auto m = model(ctx.nowMs);
        const auto plot = EnvelopeEditor::plotOf(kModalGraph);
        if (e.value == touch::kDrag && drag_ >= 0)
        {
            if (splitCatch_)
            {
                const auto rx = pickupX_.move(x, host_->state().shift);
                const auto ry = pickupY_.move(y, host_->state().shift);
                const bool xActive =
                    rx.phase == touch::GesturePhase::Dragging || rx.phase == touch::GesturePhase::DirectSet;
                const bool yActive =
                    ry.phase == touch::GesturePhase::Dragging || ry.phase == touch::GesturePhase::DirectSet;
                const bool catching =
                    rx.phase == touch::GesturePhase::Catching || ry.phase == touch::GesturePhase::Catching;
                const touch::GesturePhase phase =
                    (xActive || yActive)
                        ? ((rx.phase == touch::GesturePhase::DirectSet || ry.phase == touch::GesturePhase::DirectSet)
                               ? touch::GesturePhase::DirectSet
                               : touch::GesturePhase::Dragging)
                        : (catching ? touch::GesturePhase::Catching : touch::GesturePhase::Armed);
                const touch::Pickup2DResult res{phase, rx.valueChanged || ry.valueChanged,
                                                rx.justCaught || ry.justCaught, false, rx.value01, ry.value01};
                if (rx.valueChanged || ry.valueChanged)
                {
                    applyHandleA(rx.valueChanged, rx.value01, ry.valueChanged, ry.value01, m);
                    publishOverlay(drag_, x, y, model(ctx.nowMs), res, plot);
                }
                else if (phase == touch::GesturePhase::Catching)
                {
                    publishOverlay(drag_, x, y, m, res, plot);
                }
                return true;
            }
            const auto res = pickup_.move(x, y, host_->state().shift);
            const bool activePhase =
                res.phase == touch::GesturePhase::Dragging || res.phase == touch::GesturePhase::DirectSet;
            const bool pastEdge =
                (drag_ == 3 || (drag_ == 2 && ! m.isAdsrActive())) && (x > plot.right() || res.x01 >= 0.999f);
            if (res.valueChanged || (activePhase && pastEdge))
            {
                applyNorm(drag_, res.x01, res.y01, m, pastEdge);
                publishOverlay(drag_, x, y, model(ctx.nowMs), res, plot);
            }
            else if (res.phase == touch::GesturePhase::Catching)
            {
                publishOverlay(drag_, x, y, m, res, plot);
            }
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        for (int h = 0; h < EnvelopeEditor::kHandleCount; ++h)
        {
            if (contains(EnvelopeEditor::handleHitRect(m, h, kModalGraph), x, y))
            {
                const auto r = EnvelopeEditor::handleRect(m, h, kModalGraph);
                active_ = drag_ = h;
                from_ = to_ = window_; // freeze the time axis for the whole drag (a re-fit fed back into the value)
                const float w = std::max(1e-4f, m.windowS);
                const auto mode = host_->touchPickupMode();
                const float handleY01 =
                    std::clamp(1.0f - (r.y + r.h * 0.5f - plot.y) / std::max(1.0f, plot.h), 0.0f, 1.0f);
                float curX01 = 0.0f, curY01 = 0.5f;
                if (h == 0)
                {
                    curX01 = w > 0.0f ? std::clamp(m.attackS / w, 0.0f, 1.0f) : 0.0f;
                    curY01 = std::clamp(static_cast<float>(m.velocity) / 127.0f, 0.0f, 1.0f);
                }
                else if (h == 1)
                {
                    curX01 = std::clamp(EnvelopeEditor::sustainStartS(m) / w, 0.0f, 1.0f);
                    curY01 = std::clamp(m.sustain01, 0.0f, 1.0f);
                }
                else if (h == 2)
                {
                    curX01 = (! m.isAdsrActive() && m.holdInf)
                                 ? 1.0f
                                 : std::clamp(EnvelopeEditor::sustainEndS(m) / w, 0.0f, 1.0f);
                    curY01 = std::clamp(m.sustain01, 0.0f, 1.0f);
                }
                else
                {
                    curX01 = (m.releaseInf || (! m.isAdsrActive() && m.holdInf))
                                 ? 1.0f
                                 : std::clamp(EnvelopeEditor::releaseEndS(m) / w, 0.0f, 1.0f);
                    curY01 = handleY01;
                }
                if (h == 0 && mode == touch::PickupMode::Catch)
                {
                    // Handle A renders at the top of the plot (handleY01 ~ 0.94), independent of env.velocity:
                    // decouple X (attack) and Y (velocity) catch axes so horizontal Catch drags update attack without
                    // waiting on or jumping velocity.
                    pickup_.cancel();
                    splitCatch_ = true;
                    const auto rx = pickupX_.begin(x, curX01, plot.x, plot.right(), false, mode, host_->state().shift);
                    const auto ry = pickupY_.begin(y, curY01, plot.y, plot.bottom(), true, mode, host_->state().shift);
                    if (rx.valueChanged || ry.valueChanged)
                    {
                        applyHandleA(rx.valueChanged, rx.value01, ry.valueChanged, ry.value01, m);
                        const touch::Pickup2DResult res{rx.phase, true, rx.justCaught || ry.justCaught, false,
                                                        rx.value01, ry.value01};
                        publishOverlay(drag_, x, y, model(ctx.nowMs), res, plot);
                    }
                    return true;
                }
                pickupX_.cancel();
                pickupY_.cancel();
                splitCatch_ = false;
                const auto res = pickup_.begin(x, y, curX01, curY01, plot, true, mode, host_->state().shift);
                if (res.valueChanged)
                {
                    const bool pastEdge =
                        (drag_ == 3 || (drag_ == 2 && ! m.isAdsrActive())) && (x > plot.right() || res.x01 >= 0.999f);
                    applyNorm(drag_, res.x01, res.y01, m, pastEdge);
                    publishOverlay(drag_, x, y, model(ctx.nowMs), res, plot);
                }
                return true;
            }
        }
        return contains(kModalGraph, x, y);
    }

private:
    template <typename Get> EnvelopeModel shapeOf(Get get) const { return shape(get, host_->state()); }
    template <typename Get> static EnvelopeModel shape(Get get, const UiState& st)
    {
        EnvelopeModel m;
        const bool sync = get("env.sync", 0) >= 0.5f;
        const double bpm = std::max(20.0, std::strtod(st.bpm.text, nullptr));
        const auto ia = env::clampIndex(env::EnvStage::Attack, get("env.attack", 0));
        const auto ih = env::clampIndex(env::EnvStage::Hold, get("env.hold", 128));
        const auto id = env::clampIndex(env::EnvStage::Attack, get("env.decay", 0));
        const auto is = env::clampIndex(env::EnvStage::Attack, get("env.sustain", 127));
        const auto ir = env::clampIndex(env::EnvStage::Release, get("env.release", 0));
        m.sync = sync;
        m.attackS = env::envSeconds(env::EnvStage::Attack, ia, sync, bpm);
        m.holdInf = env::isInfinite(env::EnvStage::Hold, ih);
        m.releaseInf = env::isInfinite(env::EnvStage::Release, ir);
        m.holdS = m.holdInf ? 0 : env::envSeconds(env::EnvStage::Hold, ih, sync, bpm);
        m.decayS = id == 0 ? 0.0 : env::envSecondsExact(env::EnvStage::Release, id, sync, bpm);
        m.sustain01 = static_cast<float>(is) / 127.0f;
        m.releaseS = m.releaseInf ? 0 : env::envSeconds(env::EnvStage::Release, ir, sync, bpm);
        m.velocity = static_cast<int>(std::lround(get("env.velocity", 127)));
        m.a = get("env.attackCurve", 0) >= 0.5f ? EnvCurve::Curve : EnvCurve::Linear;
        m.r = get("env.releaseCurve", 0) >= 0.5f ? EnvCurve::Curve : EnvCurve::Linear;
        return m;
    }

    // Seconds → the nearest display index of a stage (a drag past the plot's right end = INFINITY).
    static float indexFor(env::EnvStage stage, float seconds, bool sync, double bpm, bool pastEnd) noexcept
    {
        if (pastEnd && env::hasInfinity(stage))
            return env::kInfinityIndex;
        int best = 0;
        float bestD = 1e9f;
        for (int i = 0; i <= env::kMaxFiniteIndex; ++i)
        {
            const float d = std::fabs(env::envSeconds(stage, static_cast<std::uint8_t>(i), sync, bpm) - seconds);
            if (d < bestD)
                bestD = d, best = i;
        }
        return static_cast<float>(best);
    }

    void applyHandleA(bool setAttack, float x01, bool setVelocity, float y01, const EnvelopeModel& m)
    {
        const int t = host_->state().selectedTrack;
        const double bpm = std::max(20.0, std::strtod(host_->state().bpm.text, nullptr));
        if (setAttack)
        {
            const float s = std::max(0.0f, std::clamp(x01, 0.0f, 1.0f) * m.windowS);
            setTrackParam(*host_, "env.attack", t, indexFor(env::EnvStage::Attack, s, m.sync, bpm, false));
        }
        if (setVelocity)
            setTrackParam(*host_, "env.velocity", t, std::round(std::clamp(y01, 0.0f, 1.0f) * 127.0f));
    }

    void applyNorm(int h, float x01, float y01, const EnvelopeModel& m, bool pastEnd)
    {
        const int t = host_->state().selectedTrack;
        const double bpm = std::max(20.0, std::strtod(host_->state().bpm.text, nullptr));
        const float s = std::max(0.0f, std::clamp(x01, 0.0f, 1.0f) * m.windowS);
        const float clampedY = std::clamp(y01, 0.0f, 1.0f);
        if (h == 0)
        {
            setTrackParam(*host_, "env.attack", t, indexFor(env::EnvStage::Attack, s, m.sync, bpm, false));
            setTrackParam(*host_, "env.velocity", t, std::round(clampedY * 127.0f));
        }
        else if (h == 1)
        {
            setTrackParam(*host_, "env.decay", t,
                          indexFor(env::EnvStage::Release, std::max(0.0f, s - EnvelopeEditor::holdAnchorS(m)), m.sync,
                                   bpm, false));
            setTrackParam(*host_, "env.sustain", t, std::round(clampedY * 127.0f));
        }
        else if (h == 2)
        {
            if (m.isAdsrActive())
                setTrackParam(*host_, "env.sustain", t, std::round(clampedY * 127.0f));
            else if (y01 < 0.96f)
                setTrackParam(*host_, "env.sustain", t, std::round(clampedY * 127.0f));
            else
                setTrackParam(*host_, "env.hold", t, indexFor(env::EnvStage::Hold, s, m.sync, bpm, pastEnd));
        }
        else
            setTrackParam(*host_, "env.release", t,
                          indexFor(env::EnvStage::Release, std::max(0.0f, s - EnvelopeEditor::sustainEndS(m)), m.sync,
                                   bpm, pastEnd));
    }

    void publishOverlay(int h, float x, float y, const EnvelopeModel& m, const touch::Pickup2DResult& res,
                        RectF plot) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        if (splitCatch_)
        {
            const int dx = pickupX_.catchDirection();
            const int dy = pickupY_.catchDirection();
            ov.ghostValue01 = dx != 0 ? pickupX_.startValue01() : (dy != 0 ? pickupY_.startValue01() : pickupX_.startValue01());
            ov.catchDir = dx != 0 ? dx : dy;
        }
        else
        {
            ov.ghostValue01 = pickup_.startX01();
            const int dx = pickup_.catchDirX();
            ov.catchDir = dx != 0 ? dx : pickup_.catchDirY();
        }
        ov.targetRect = plot;
        ov.showCrosshair = (h == 0 || h == 1);
        constexpr std::string_view kLabels[EnvelopeEditor::kHandleCount] = {"ATTACK", "DECAY", "SUSTAIN", "RELEASE"};
        const int sustainPct = static_cast<int>(std::lround(std::clamp(m.sustain01, 0.0f, 1.0f) * 100.0f));
        char val[32]{};
        if (h == 0)
        {
            if (m.attackS < 1.0f)
                std::snprintf(val, sizeof val, "%dms  V:%d", static_cast<int>(std::lround(m.attackS * 1000.0f)),
                              m.velocity);
            else
                std::snprintf(val, sizeof val, "%.2fs  V:%d", static_cast<double>(m.attackS), m.velocity);
        }
        else if (h == 1)
        {
            if (m.decayS < 1.0)
                std::snprintf(val, sizeof val, "%dms  S:%d%%", static_cast<int>(std::lround(m.decayS * 1000.0)),
                              sustainPct);
            else
                std::snprintf(val, sizeof val, "%.2fs  S:%d%%", m.decayS, sustainPct);
        }
        else if (h == 2)
        {
            if (! m.isAdsrActive())
            {
                if (m.holdInf)
                    std::snprintf(val, sizeof val, "H:INF  S:100%%");
                else if (m.holdS < 1.0f)
                    std::snprintf(val, sizeof val, "H:%dms  S:100%%", static_cast<int>(std::lround(m.holdS * 1000.0f)));
                else
                    std::snprintf(val, sizeof val, "H:%.2fs  S:100%%", static_cast<double>(m.holdS));
            }
            else if (! m.holdInf && m.holdS > m.attackS)
            {
                if (m.holdS < 1.0f)
                    std::snprintf(val, sizeof val, "S:%d%%  H:%dms", sustainPct,
                                  static_cast<int>(std::lround(m.holdS * 1000.0f)));
                else
                    std::snprintf(val, sizeof val, "S:%d%%  H:%.2fs", sustainPct, static_cast<double>(m.holdS));
            }
            else
                std::snprintf(val, sizeof val, "%d%%", sustainPct);
        }
        else
        {
            if (m.releaseInf)
                std::snprintf(val, sizeof val, "INF");
            else if (m.releaseS < 1.0f)
                std::snprintf(val, sizeof val, "%d ms", static_cast<int>(std::lround(m.releaseS * 1000.0f)));
            else
                std::snprintf(val, sizeof val, "%.2f s", static_cast<double>(m.releaseS));
        }
        ov.setText(kLabels[std::clamp(h, 0, EnvelopeEditor::kHandleCount - 1)], val);
        host_->setTouchOverlay(ov);
    }

    // SETTING: the popup of Hold, Attack Curve, Release Curve, Sync, Retrigger, Velocity Sens, and Bypass — a popup of
    // the popup stack (ampenvelope/Commands.md).
    void openSetting() { host_->open("env.setting"); }

    static constexpr int kTrackedValues = 6; // lint-ok: attack, hold, decay, sustain, release, inf flags
    ScreenHost* host_;
    touch::TouchPickup2D pickup_{};
    touch::TouchPickup1D pickupX_{};
    touch::TouchPickup1D pickupY_{};
    bool splitCatch_ = false;
    int active_ = 1, drag_ = -1;
    mutable EnvelopeModel ghost_{};
    mutable float last_[kTrackedValues] = {-1, -1, -1, -1, -1, -1};
    mutable double changedAtMs_ = -1e9, animFromMs_ = -1e9;
    mutable float window_ = 0, from_ = 0, to_ = 0;
    mutable int fitScene_ = -1;
    mutable int fitTrack_ = -1; // the scene/track the window was fitted for
    mutable bool playing_ = false;
};

std::unique_ptr<Widget> makeEnvelopeEditor(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<AmpEnvelopeBody>(a);
}

constexpr RailItemSpec kAmpRail[] = {{RailItemSpec::Kind::Button, ""},
                                     {RailItemSpec::Kind::Button, "SETTING"},
                                     {RailItemSpec::Kind::Toggle, "SYNC", {}, "env.sync"}};
} // namespace

void registerAmpEnvelope(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("EnvelopeEditor", &makeEnvelopeEditor);
    screens.add(ScreenSpec{
        .id = "track.ampEnvelope",
        .title = "AMP ENVELOPE",
        .parent = "track.menu",
        .body = BodyTemplate::RailContent,
        .contextBar = ContextBarKind::TrackContext,
        .rail = kAmpRail,
        .bodyComponent = "EnvelopeEditor",
        .strip = {"AMP ENVELOPE",
                  {"env.attack", "env.decay", "env.sustain", "env.release", "env.velocity", "track.triggerMode"}},
        .modal = true});
}
} // namespace gui::screens
