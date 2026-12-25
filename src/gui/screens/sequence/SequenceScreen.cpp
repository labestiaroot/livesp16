// SEQUENCE (07-ui-design/screens/sequence.md; UI-245…249, UI-345, UID-750…761; v1 ui/screens/sequence). Template
// grid, context bar trackContext, no rail: StepGrid + StepRuler of the selected track's shown bar, then TRIGGER TYPE
// (the step keys' entry type, UiState::stepEntry), BAR (follows the bar keys; bars past the pattern length disabled),
// CLEAR TRIGGERS and QUANTIZE; knob strip OFF SET · RETRIGGER CNT · RETRIGGER SPD | SHIFT · SHIFT AREA · TRANSPOSE
// (separator after column 3).
//   - Step keys toggle target steps (UI-246; cleared on leaving: the targets live in the body). Holding a step key and
//     turning a lockable column still locks (UID-759, the shell's hold + turn); a release after such a turn does not
//     toggle the target. A tap on a cell toggles its target; a long-press (≥ 500 ms) holds the step.
//   - Columns 1–3 act on the targets (UID-755, SEQ-038): while targets exist the columns show the targets' value
//     (`—` when they differ, UID-760) and a turn writes each target's lock (ParamSource::setLock, pattern step 1–64;
//     offsets relative to each target, counts and speeds stepped from the first); with no target the shell edits the
//     track values, which apply to every unlocked step.
//   - SHIFT (column 4, relative) rotates the track's triggers inside SHIFT AREA (BAR = the shown bar, ALL = the
//     pattern) one step per detent (SEQ-036): command `seq.shift`.
//   - CLEAR TRIGGERS asks first (the domain's destructive message, command `seq.confirmClear`); QUANTIZE zeroes the
//     targets' offsets (all steps of the bar when none) without asking, with a toast (UID-758).
// The pattern's cells and the playing step come from the "sequence" view (SequenceView.h); commands in Commands.md.
// seq.shift has no catalogue row (v1 kept it as a parameter): a screen-local column.
#include "gui/screens/sequence/SequenceShiftStrip.h"
#include "gui/screens/sequence/SequenceView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/Segmented.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/StepRuler.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// PR-D2 D-14 / B6B: single compact 64 lpx bottom tool row (TRIGGER TYPE · RAND SLICES · passive BAR x/y · CLEAR ·
// QUANTIZE), maximizing StepGrid.
constexpr float kRowY = L::contentBottom - 64; // y = 592..656
constexpr RectF kTriggerType{16, kRowY, 444, 64};
constexpr RectF kRandSlices{468, kRowY, 132, 64};
constexpr RectF kBarReadout{608, kRowY, 136, 64};
constexpr RectF kClear{752, kRowY, 248, 64};
constexpr RectF kQuantize{1016, kRowY, 248, 64};
constexpr RectF kRulerLane{StepRuler::kX0, StepRuler::kTop - 16.0f, StepRuler::kW,
                           (StepRuler::kBase + 32.0f) - (StepRuler::kTop - 16.0f)};
static_assert(L::onGrid(kTriggerType) && L::onGrid(kRandSlices) && L::onGrid(kBarReadout) && L::onGrid(kClear) &&
              L::onGrid(kQuantize));
static_assert(L::insideTemplate(BodyTemplate::Grid, kTriggerType) &&
              L::insideTemplate(BodyTemplate::Grid, kRandSlices) &&
              L::insideTemplate(BodyTemplate::Grid, kBarReadout) && L::insideTemplate(BodyTemplate::Grid, kClear) &&
              L::insideTemplate(BodyTemplate::Grid, kQuantize));

int rulerStepAt(float x) noexcept
{
    return std::clamp(static_cast<int>((x - StepRuler::kX0) / StepGrid::kPitch) + 1, 1, kStepsPerBar);
}
constexpr std::string_view kTypes[] = {"FULL", "HALF", "PARAM"};
constexpr std::string_view kColumnIds[3] = {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed"};
constexpr int kTargetColumns = 3, kColShift = 3, kBarsMax = base::kStepsPerPattern / kStepsPerBar;
constexpr double kLongPressMs = 500;
constexpr std::uint16_t kBarMask = 0xFFFFu; // lint-ok: one bar's step bits

int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

class SequenceBody final : public Widget, public StripOwner
{
public:
    explicit SequenceBody(const BodyArgs& a) noexcept : host_(a.host) {}
    ~SequenceBody() override
    {
        if (boundShift_ && host_ != nullptr)
            host_->bindStrip(nullptr);
        if (host_ != nullptr && rulerPickup_.active())
            host_->clearTouchOverlay();
        if (heldByTouch_ && touchStep_ > 0 && host_ != nullptr)
            releaseTouchHold(touchStep_);
    }

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        syncStripBinding();
        const_cast<SequenceBody*>(this)->sync(ctx.nowMs);
        const auto& v = view();
        if (host_ != nullptr)
        {
            drawnHeldMask_ = host_->state().effectiveStepHeldMask();
            drawnHeldStep_ = host_->state().stepHeld;
            drawnPadMuteView_ = host_->state().padMuteView;
            drawnShift_ = host_->state().shift;
        }
        drawnPlayStep_ = v.playStep;
        drawnLoopStart_ = v.trackLoopStart;
        drawnLoopLen_ = v.trackLoopLen;
        drawnCanRand_ = v.canRandomizeSlices;
        const auto& m = model(ctx.nowMs);
        StepGrid::draw(dl, ctx, m);
        StepRuler::draw(dl, ctx, m);

        SegmentedModel type{kTypes, triggerType(), 0, "TRIGGER TYPE", 0, focus_ == 0};
        Segmented::draw(dl, ctx, kTriggerType, type);

        // Passive BAR x/y indicator (PR-D2 D-14: bar switching uses physical Bar1..Bar4 keys; follows playhead when
        // sequenceFollow ON).
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        if (host_ != nullptr && host_->state().padMuteView != UiState::PadMuteView::None)
        {
            const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
            const auto pmCol = solo ? p.warn : p.accent;
            dl.fill({StepGrid::kPanel.x, StepGrid::kPanel.y, StepGrid::kPanel.w, 2.0f}, pmCol);
            const RectF chip{StepGrid::kPanel.right() - 160.0f, StepGrid::kPanel.y + 6.0f, 148.0f, 20.0f};
            dl.fill(chip, p.surface2, rad);
            dl.stroke(chip, pmCol, 1.5f, rad);
            const int r1 = std::clamp(host_->state().activeScene(), 0, base::kRacks - 1) + 1;
            muteChipText_.format(solo ? "SOLO R%02d T%02d" : "MUTE R%02d T%02d", r1, host_->state().selectedTrack);
            dl.text(chip.x + chip.w * 0.5f, chip.y + chip.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption, pmCol,
                    muteChipText_.view());
        }
        const int curBar = bar();
        const int bars = barCount();
        const bool follow = host_ != nullptr && host_->state().sequenceFollow;
        dl.fill(kBarReadout, p.surface1, rad);
        dl.stroke(kBarReadout, follow ? p.accent : p.borderStrong, ctx.style.outlineWidth, rad);
        barText_.format("BAR %d/%d", curBar, bars);
        dl.text(kBarReadout.x + kBarReadout.w * 0.5f, kBarReadout.y + (follow ? 24.0f : 32.0f), Align::Centre,
                TextStyleId::Title, p.text1, barText_.view());
        if (follow)
            dl.text(kBarReadout.x + kBarReadout.w * 0.5f, kBarReadout.y + 48.0f, Align::Centre, TextStyleId::Caption,
                    p.accent, "FOLLOW ON");

        Button::draw(dl, ctx, kClear, {"CLEAR TRIGGERS", ButtonStyle::Plain, false, pressed_ == 1, focus_ == 1});
        Button::draw(dl, ctx, kQuantize, {"QUANTIZE", ButtonStyle::Plain, false, pressed_ == 2, focus_ == 2});
        Button::draw(dl, ctx, kRandSlices,
                     {"RAND SLICES", v.canRandomizeSlices ? ButtonStyle::Primary : ButtonStyle::Plain,
                      ! v.canRandomizeSlices, pressed_ == 3, focus_ == 3});
    }

    bool dirty(double) const override
    {
        if (targets_ != 0)
            return true;
        if (host_ == nullptr)
            return false;
        const auto& st = host_->state();
        const auto& v = view();
        return st.playing || st.effectiveStepHeldMask() != drawnHeldMask_ || st.stepHeld != drawnHeldStep_ ||
               v.playStep != drawnPlayStep_ || st.padMuteView != drawnPadMuteView_ || st.shift != drawnShift_ ||
               v.trackLoopStart != drawnLoopStart_ || v.trackLoopLen != drawnLoopLen_ ||
               v.canRandomizeSlices != drawnCanRand_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            stepKey(hal::indexOf(e.control), e.kind == Kind::Press);
            return true;
        }
        if (e.kind == Kind::Press && e.control >= hal::Control::Bar1 && e.control <= hal::Control::Bar4)
        {
            selectBar(static_cast<int>(e.control) - static_cast<int>(hal::Control::Bar1) + 1);
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, 3); // TRIGGER TYPE → CLEAR → QUANTIZE → RAND SLICES
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(focus_, -1);
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e, ctx);
        return false;
    }

    // --- the knob strip (StripOwner): columns 1–3 on the targets, SHIFT + SHIFT layer ---
    const ColumnSpec* stripSpec(std::string_view key) const override { return seq_shift::findColumnSpec(key); }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (host_ == nullptr)
            return;
        syncStripBinding();
        if (host_->state().shift && column >= 1 && column <= 5)
        {
            const std::uint16_t held = host_->state().effectiveStepHeldMask();
            const std::uint64_t stepMask = held != 0 ? (static_cast<std::uint64_t>(held) << firstStep()) : targets_;
            seq_shift::fillShiftColumn(column, view(), stepMask, c, columnText_[static_cast<std::size_t>(column)]);
            return;
        }
        if (column >= kTargetColumns || targets_ == 0 || host_->state().effectiveStepHeldMask() != 0)
            return;
        float first = 0;
        bool mixed = false;
        int n = 0;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if ((targets_ >> i & 1u) != 0)
            {
                const float v = targetValue(column, i);
                if (n++ == 0)
                    first = v;
                else if (v != first)
                    mixed = true;
            }
        c.value = first;
        if (mixed)
            c.valueText = "\xE2\x80\x94"; // — (UID-760)
        else if (c.spec != nullptr)
        {
            auto& text = columnText_[static_cast<std::size_t>(column)];
            const int len = c.spec->formatValue(first, text.data(), static_cast<int>(text.size()));
            c.valueText = std::string_view(text.data(), static_cast<std::size_t>(std::max(0, len)));
        }
    }
    long long stripSteps(int column, const ColumnSpec&, bool) const override
    {
        return (host_ == nullptr || ! host_->state().shift) && column == kColShift ? 0 : -1;
    }
    bool stripTurn(int column, const ColumnSpec& spec, int detents, bool fine) override
    {
        if (host_ != nullptr && host_->state().shift && column >= 1 && column <= 5)
        {
            syncStripBinding();
            const std::uint16_t held = host_->state().effectiveStepHeldMask();
            const std::uint64_t stepMask = held != 0 ? (static_cast<std::uint64_t>(held) << firstStep()) : targets_;
            if (seq_shift::handleShiftTurn(column, detents, host_->state().selectedTrack - 1, view(), stepMask, *host_))
            {
                if (held != 0)
                    shiftEditedDuringHold_ = static_cast<std::uint16_t>(shiftEditedDuringHold_ | held);
                return true;
            }
        }
        if (host_ == nullptr || host_->state().effectiveStepHeldMask() != 0)
            return false; // hold + turn: the shell writes the held step's lock
        const int track = host_->state().selectedTrack - 1;
        if (column == kColShift) // SHIFT (SEQ-036)
        {
            const bool all = std::lround(trackParam(*host_, "seq.shiftArea", track + 1, 1)) != 0;
            host_->command({"seq.shift", track, all ? -1 : bar() - 1, detents});
            return true;
        }
        if (column >= kTargetColumns || targets_ == 0)
            return false; // no target: the shell edits the track value
        // Multi-target edits (offset, retrigger count/speed) route through setLockMulti() for a single Undo entry.
        const std::string_view key = kColumnIds[static_cast<std::size_t>(column)];
        const auto scope = host_->state().trackScope();
        if (std::popcount(targets_) > 1)
        {
            const int firstIdx = std::countr_zero(targets_);
            if (firstIdx < base::kStepsPerPattern)
            {
                const float first = targetValue(column, firstIdx);
                const float next = spec.step(first, detents, fine);
                if (! host_->values().setLockMulti(key, scope, targets_, next))
                {
                    for (int i = 0; i < base::kStepsPerPattern; ++i)
                        if ((targets_ >> i & 1u) != 0)
                            host_->values().setLock(key, scope, i + 1, next);
                }
            }
            return true;
        }
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if ((targets_ >> i & 1u) != 0)
            {
                const float own = targetValue(column, i);
                host_->values().setLock(key, scope, i + 1, spec.step(own, detents, fine));
            }
        return true;
    }

private:
    const SequenceView& view() const noexcept
    {
        static const SequenceView kEmpty{}; // rt-ok: message-thread constant, the empty pattern
        const auto* v = host_ != nullptr ? host_->viewAs<SequenceView>("sequence") : nullptr;
        return v != nullptr ? *v : kEmpty;
    }
    int barCount() const noexcept { return std::clamp((view().length + kStepsPerBar - 1) / kStepsPerBar, 1, kBarsMax); }
    // The bar shown: the UI state's, which the BAR keys set too (inside the pattern length).
    int bar() const noexcept { return std::clamp(host_->state().shownBar + 1, 1, barCount()); }
    int firstStep() const noexcept { return (bar() - 1) * kStepsPerBar; }
    // TRIGGER TYPE: the UI state's, which the step keys enter on every screen.
    int triggerType() const { return host_ != nullptr ? std::clamp(host_->state().stepEntry, 0, 2) : 0; }
    void setTriggerType(int type) { host_->state().stepEntry = type; }

    void syncStripBinding() const
    {
        if (host_ == nullptr)
            return;
        const bool shift = host_->state().shift;
        if (shift != boundShift_)
        {
            boundShift_ = shift;
            host_->bindStrip(boundShift_ ? &seq_shift::kShiftStrip : nullptr);
        }
    }

    // The grid model now.
    const StepGridModel& model(double nowMs) const
    {
        auto& m = model_;
        if (host_ == nullptr)
            return m;
        auto& h = *host_;
        const auto& st = h.state();
        const auto& v = view();
        const int t = st.selectedTrack;
        m.track = t;
        m.length = v.length;
        m.bar = bar();
        m.colour = theme::trackColour(padColour(h, t));
        m.muted = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].muted;
        m.trackLoopStart = v.trackLoopStart;
        m.trackLoopLen = v.trackLoopLen;
        m.shiftHeld = st.shift;
        const int baseStep = firstStep();
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const auto src = static_cast<std::size_t>(baseStep + n);
            const auto dst = static_cast<std::size_t>(n);
            m.cells[dst] = v.cells[src];
            m.stepCond[dst] = v.stepCond[src];
            m.stepProb[dst] = v.stepProb[src];
        }
        m.targets = static_cast<std::uint16_t>(targets_ >> firstStep() & kBarMask);
        const bool phase = std::fmod(nowMs, 500.0) < 250.0; // target marks flash at 2 Hz (UID-755)
        m.flashing = phase ? m.targets : 0;
        m.heldStep = st.stepHeld;
        m.heldMask = st.effectiveStepHeldMask();
        m.playStep = 0;
        m.playFraction = 0;
        if (st.playing && v.playStep > 0 && (v.playStep - 1) / kStepsPerBar == bar() - 1)
        {
            m.playStep = (v.playStep - 1) % kStepsPerBar + 1;
            m.playFraction = v.playFraction;
        }
        return m;
    }

    // Step i's (0-based) value of column k: its lock, else the track value (SEQ-038).
    float targetValue(int k, int step) const
    {
        const std::string_view key = kColumnIds[static_cast<std::size_t>(k)];
        const auto scope = host_->state().trackScope();
        float v = 0;
        if (host_->values().lockOf(key, scope, step + 1, v))
            return v;
        return host_->values().get(key, scope);
    }

    // --- step keys / cells ---
    void stepKey(int n, bool down)
    {
        if (n < 1 || n > kStepsPerBar)
            return;
        const auto bit = static_cast<std::uint16_t>(std::uint16_t{1} << (n - 1));
        const auto s = static_cast<std::size_t>(n - 1);
        if (down)
        {
            pressMask_ = static_cast<std::uint16_t>(pressMask_ | bit);
            shiftEditedDuringHold_ = static_cast<std::uint16_t>(shiftEditedDuringHold_ & ~bit);
            for (int k = 0; k < kTargetColumns; ++k)
                pressLocked_[s][static_cast<std::size_t>(k)] =
                    lockNow(k, n, pressLock_[s][static_cast<std::size_t>(k)]);
            return;
        }
        if ((pressMask_ & bit) == 0)
            return;
        pressMask_ = static_cast<std::uint16_t>(pressMask_ & ~bit);
        const bool shiftEdited = (shiftEditedDuringHold_ & bit) != 0;
        shiftEditedDuringHold_ = static_cast<std::uint16_t>(shiftEditedDuringHold_ & ~bit);
        if (shiftEdited)
            return;
        for (int k = 0; k < kTargetColumns; ++k) // hold + turn made a lock: no target toggle (UID-759)
        {
            float v = 0;
            const bool locked = lockNow(k, n, v);
            if (locked != pressLocked_[s][static_cast<std::size_t>(k)] ||
                (locked && v != pressLock_[s][static_cast<std::size_t>(k)]))
                return;
        }
        toggleTarget(n);
    }
    bool lockNow(int k, int n, float& v) const
    {
        return host_->values().lockOf(kColumnIds[static_cast<std::size_t>(k)], host_->state().trackScope(),
                                      firstStep() + n, v);
    }
    void toggleTarget(int n) { targets_ ^= std::uint64_t{1} << (firstStep() + n - 1); }
    void selectBar(int b)
    {
        if (b >= 1 && b <= barCount())
            host_->state().shownBar = b - 1; // bars past the length stay disabled (UID-754)
    }

    // --- bottom row ---
    void activate(int control, int segment)
    {
        switch (control)
        {
        case 0:
            setTriggerType(segment >= 0 ? segment : (triggerType() + 1) % 3);
            break;
        case 1:
            askClear();
            break;
        case 2:
            quantize();
            break;
        case 3:
            if (view().canRandomizeSlices)
                host_->command({"seq.randomizeSlices", host_->state().selectedTrack - 1});
            break;
        default:
            break;
        }
        focus_ = control;
    }

    // The steps an action works on: the shown bar's targets, else every step of the bar (bit n = step n + 1).
    std::uint16_t barSteps() const noexcept
    {
        const auto shown = static_cast<std::uint16_t>(targets_ >> firstStep() & kBarMask);
        return shown != 0 ? shown : kBarMask;
    }

    void askClear()
    {
        const auto& v = view();
        const auto mask = barSteps();
        int triggers = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
            triggers +=
                (mask >> n & 1u) != 0 && v.cells[static_cast<std::size_t>(firstStep() + n)].kind != StepKind::Empty ? 1
                                                                                                                    : 0;
        if (triggers == 0)
        {
            host_->showToast("No triggers to clear");
            return;
        }
        // The domain asks "Clear N triggers on track T, bar B?" (CANCEL / CLEAR) and clears on CLEAR.
        host_->command({"seq.confirmClear", host_->state().selectedTrack - 1, bar() - 1, mask});
    }

    void quantize()
    {
        const auto& v = view();
        const auto mask = barSteps();
        int moved = 0;
        for (int n = 0; n < kStepsPerBar; ++n)
        {
            const auto& c = v.cells[static_cast<std::size_t>(firstStep() + n)];
            moved += (mask >> n & 1u) != 0 && c.kind != StepKind::Empty && c.offset24 != 0 ? 1 : 0;
        }
        host_->command({"seq.quantize", host_->state().selectedTrack - 1, bar() - 1, mask});
        char text[48];
        std::snprintf(text, sizeof text, "Quantized %d trigger%s", moved, moved == 1 ? "" : "s");
        host_->showToast(text);
    }

    void releaseTouchHold(int n)
    {
        if (n < 1 || n > kStepsPerBar || host_ == nullptr)
            return;
        const auto bit = static_cast<std::uint16_t>(std::uint16_t{1} << (n - 1));
        auto& st = host_->state();
        st.stepHeldMask = static_cast<std::uint16_t>(st.stepHeldMask & ~bit);
        if (st.stepHeldMask == 0)
            st.stepHeld = 0;
        else if (st.stepHeld == n)
            st.stepHeld = std::countr_zero(st.stepHeldMask) + 1;
    }

    void offsetRange(float& lo, float& hi) const noexcept
    {
        if (const auto* sp = host_->values().spec("seq.offset"); sp != nullptr && sp->maxValue > sp->minValue)
        {
            lo = sp->minValue;
            hi = sp->maxValue;
            return;
        }
        lo = -24.0f;
        hi = 24.0f;
    }

    void publishRulerOverlay(int stepInBar, float x, float y, float offsetVal, const touch::PickupResult& res) const
    {
        touch::TouchOverlayState ov{};
        ov.active = true;
        ov.fingerX = x;
        ov.fingerY = y;
        ov.phase = res.phase;
        ov.ghostValue01 = rulerPickup_.startValue01();
        ov.catchDir = rulerPickup_.catchDirection();
        ov.targetRect = kRulerLane;
        char lbl[24]{}, val[24]{};
        std::snprintf(lbl, sizeof lbl, "STEP %d OFFSET", firstStep() + stepInBar);
        const int iv = static_cast<int>(std::lround(offsetVal));
        if (iv > 0)
            std::snprintf(val, sizeof val, "+%d/24", iv);
        else
            std::snprintf(val, sizeof val, "%d/24", iv);
        ov.setText(lbl, val);
        host_->setTouchOverlay(ov);
    }

    bool touchAt(const hal::ControlEvent& e, UiContext& ctx)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kDrag)
        {
            if (rulerStep_ > 0)
            {
                float lo = -24.0f, hi = 24.0f;
                offsetRange(lo, hi);
                if (host_->state().shift)
                {
                    const int n = rulerStepAt(x);
                    const float y01 = std::clamp(1.0f - (y - kRulerLane.y) / kRulerLane.h, 0.0f, 1.0f);
                    const float val = std::round(lo + y01 * (hi - lo));
                    host_->values().setLock("seq.offset", host_->state().trackScope(), firstStep() + n, val);
                    (void)rulerPickup_.move(y, true);
                    rulerStep_ = n;
                    publishRulerOverlay(n, x, y, val, {touch::GesturePhase::DirectSet, true, false, false, y01});
                    return true;
                }
                const auto res = rulerPickup_.move(y, false);
                const int patStep = firstStep() + rulerStep_;
                if (res.valueChanged)
                {
                    const float val = std::round(lo + res.value01 * (hi - lo));
                    host_->values().setLock("seq.offset", host_->state().trackScope(), patStep, val);
                    publishRulerOverlay(rulerStep_, x, y, val, res);
                }
                else if (res.phase == touch::GesturePhase::Catching)
                {
                    publishRulerOverlay(rulerStep_, x, y, targetValue(0, patStep - 1), res);
                }
                return true;
            }
            if (touchStep_ <= 0 || heldByTouch_)
                return false;
            const int n = StepGrid::stepAt(x, y);
            if (n > 0 && n != touchStep_)
            {
                if (! touchSwiping_)
                {
                    touchSwiping_ = true;
                    const auto prevBit = static_cast<std::uint16_t>(std::uint16_t{1} << (touchStep_ - 1));
                    toggleTarget(touchStep_);
                    touchSwipedMask_ = static_cast<std::uint16_t>(touchSwipedMask_ | prevBit);
                }
                const auto curBit = static_cast<std::uint16_t>(std::uint16_t{1} << (n - 1));
                if ((touchSwipedMask_ & curBit) == 0)
                {
                    toggleTarget(n);
                    touchSwipedMask_ = static_cast<std::uint16_t>(touchSwipedMask_ | curBit);
                }
                touchStep_ = n;
            }
            return true;
        }
        if (e.value == touch::kUp)
        {
            if (rulerStep_ > 0 || rulerPickup_.active())
            {
                const int step = rulerStep_;
                rulerStep_ = 0;
                const auto res = rulerPickup_.end();
                host_->clearTouchOverlay();
                if (res.wasCleanTap && step > 0)
                    toggleTarget(step);
                return true;
            }
            if (touchStep_ > 0)
            {
                if (heldByTouch_)
                    releaseTouchHold(touchStep_);
                else if (! touchSwiping_)
                    toggleTarget(touchStep_);
            }
            touchStep_ = 0;
            heldByTouch_ = false;
            touchSwiping_ = false;
            touchSwipedMask_ = 0;
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        if (host_->state().padMuteView != UiState::PadMuteView::None)
        {
            const RectF kHeaderBand{StepGrid::kPanel.x, StepGrid::kPanel.y, StepGrid::kPanel.w,
                                    StepGrid::kCellY - StepGrid::kPanel.y - 8.0f};
            if (contains(kHeaderBand, x, y) || contains(kBarReadout, x, y))
            {
                const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
                const int t0 = (host_->state().selectedTrack - 1) & (base::kTracks - 1);
                host_->command({solo ? "track.toggleSolo" : "track.toggleMute", t0});
                return true;
            }
        }
        if (const int n = StepGrid::stepAt(x, y); n > 0)
        {
            touchStep_ = n;
            touchAtMs_ = ctx.nowMs;
            heldByTouch_ = false;
            touchSwiping_ = false;
            touchSwipedMask_ = 0;
            return true;
        }
        if (contains(kRulerLane, x, y))
        {
            const int n = rulerStepAt(x);
            const int patStep = firstStep() + n;
            rulerStep_ = n;
            float lo = -24.0f, hi = 24.0f;
            offsetRange(lo, hi);
            const float cur = targetValue(0, patStep - 1);
            const float curNorm = std::clamp((cur - lo) / std::max(1.0f, hi - lo), 0.0f, 1.0f);
            const auto res = rulerPickup_.begin(y, curNorm, kRulerLane.y, kRulerLane.bottom(), true,
                                                host_->touchPickupMode(), host_->state().shift);
            if (res.valueChanged)
            {
                const float val = std::round(lo + res.value01 * (hi - lo));
                host_->values().setLock("seq.offset", host_->state().trackScope(), patStep, val);
                publishRulerOverlay(n, x, y, val, res);
            }
            return true;
        }
        if (const int seg = segmentAt(kTriggerType, 3, x, y); seg >= 0)
            activate(0, seg);
        else if (contains(kBarReadout, x, y))
        {
            const int bars = barCount();
            if (bars > 1)
                selectBar((bar() % bars) + 1);
        }
        else if (contains(kClear, x, y))
        {
            pressed_ = 1;
            activate(1, -1);
        }
        else if (contains(kQuantize, x, y))
        {
            pressed_ = 2;
            activate(2, -1);
        }
        else if (contains(kRandSlices, x, y))
        {
            if (view().canRandomizeSlices)
            {
                pressed_ = 3;
                activate(3, -1);
            }
        }
        else
            return false;
        return true;
    }

    // --- per frame: sequenceFollow playhead sync + long-press hold ---
    void sync(double nowMs)
    {
        syncStripBinding();
        if (host_ == nullptr)
            return;
        auto& st = host_->state();
        if (st.playing && st.sequenceFollow)
        {
            const auto& v = view();
            if (v.playStep > 0)
            {
                const int playBar0 = std::clamp((v.playStep - 1) / kStepsPerBar, 0, barCount() - 1);
                st.shownBar = playBar0;
            }
        }
        if (touchStep_ > 0 && ! heldByTouch_ && ! touchSwiping_ && nowMs - touchAtMs_ >= kLongPressMs)
        {
            heldByTouch_ = true;
            const auto bit = static_cast<std::uint16_t>(std::uint16_t{1} << (touchStep_ - 1));
            st.stepHeldMask = static_cast<std::uint16_t>(st.stepHeldMask | bit);
            st.stepHeld = touchStep_; // a long-press holds the step (sequence.md "Interactions")
        }
    }

    ScreenHost* host_;
    mutable StepGridModel model_{};
    std::uint64_t targets_ = 0; // bit s = pattern step s (0-based) is a target
    int focus_ = 0;             // TRIGGER TYPE has the focus on entry (mockup)
    int pressed_ = -1;
    std::uint16_t pressMask_ = 0;
    std::uint16_t shiftEditedDuringHold_ = 0;
    std::array<std::array<bool, kTargetColumns>, kStepsPerBar> pressLocked_{};
    std::array<std::array<float, kTargetColumns>, kStepsPerBar> pressLock_{};
    touch::TouchPickup1D rulerPickup_{};
    int rulerStep_ = 0;
    int touchStep_ = 0;
    double touchAtMs_ = 0;
    bool heldByTouch_ = false;
    bool touchSwiping_ = false;
    std::uint16_t touchSwipedMask_ = 0;
    mutable std::array<std::array<char, 24>, base::kKnobs> columnText_{};
    mutable FixedText<24> barText_{};
    mutable std::uint16_t drawnHeldMask_ = 0;
    mutable int drawnHeldStep_ = 0;
    mutable int drawnPlayStep_ = 0;
    mutable UiState::PadMuteView drawnPadMuteView_ = UiState::PadMuteView::None;
    mutable bool boundShift_ = false;
    mutable bool drawnShift_ = false;
    mutable int drawnLoopStart_ = 0;
    mutable int drawnLoopLen_ = kStepsPerBar;
    mutable bool drawnCanRand_ = false;
    mutable FixedText<16> muteChipText_{}; // lint-ok: text buffer size
};

std::unique_ptr<Widget> makeSequenceBody(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<SequenceBody>(a);
}
} // namespace

void registerSequence(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("StepGrid", &makeSequenceBody);
    screens.add(ScreenSpec{.id = "track.sequence",
                           .title = "SEQUENCE",
                           .parent = "track.menu",
                           .body = BodyTemplate::Grid,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "StepGrid",
                           .strip = {"SEQUENCE",
                                     {"seq.offset", "seq.retriggerCount", "seq.retriggerSpeed", "seq.shift",
                                      "seq.shiftArea", "seq.transpose"},
                                     1u << 3}}); // separator before column 4 (KnobStrip groupMask)
}
} // namespace gui::screens
