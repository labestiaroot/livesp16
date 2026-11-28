// SEQUENCE (07-ui-design/screens/sequence.md; UI-245…249, UI-345, UID-750…761) + 128-Step (BAR 1..8 / 1-64 &
// 65-128 page selector) + ClipSoundSource Launch Grid (Split 8+8 Group A/B, Stopped/Queued/Playing/Recording,
// quantized launch). Template grid, context bar trackContext, no rail.
#include "core/commands/Command.h"
#include "core/commands/CommandGroup.h"
#include "core/commands/perf/ShiftSteps.h"
#include "core/commands/sequencer/SequencerCommands.h"
#include "core/model/ClipSlot.h"
#include "core/model/Project.h"
#include "ui/input/steps/StepController.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/screens/sequence/M2Commands.h"
#include "ui/screens/sequence/M2Session.h"
#include "ui/screens/sequence/SequenceAccess.h"
#include "ui/shell/Feeds.h"
#include "ui/shell/Layout.h"
#include "ui/shell/Popup.h"
#include "ui/shell/StripOwner.h"
#include "ui/theme/Draw.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/Segmented.h"
#include "ui/widgets/StepGrid.h"
#include "ui/widgets/StepRuler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

constexpr RectF kTriggerType{16, 512, 472, 88}, kBar{504, 512, 488, 88}, kClear{1008, 512, 120, 88},
    kQuantize{1144, 512, 120, 88};
// Compact 44 x 52 lpx margin toggles on the right edge of StepGrid::kPanel (outside cells 1..16 & ruler).
constexpr RectF kPageBtn{1216, 200, 44, 52}, kClipsBtn{1216, 260, 44, 52};

// ClipSoundSource launch matrix bottom row & grid geometry (all >= 44 lpx, on 4-lpx grid).
constexpr RectF kClipQuant{16, 512, 472, 88}, kClipSource{504, 512, 320, 88}, kClipStopAll{840, 512, 200, 88},
    kClipBackSteps{1056, 512, 208, 88};
constexpr RectF kClipSrcToggleTop{940, 154, 260, 44};

constexpr std::string_view kTypes[] = {"FULL", "HALF", "PARAM"};
constexpr std::string_view kBarsPage0[] = {"BAR1", "BAR2", "BAR3", "BAR4"};
constexpr std::string_view kBarsPage1[] = {"BAR5", "BAR6", "BAR7", "BAR8"};
constexpr std::string_view kClipQuantLabels[] = {"FREE", "1/16", "BEAT", "BAR"};
constexpr std::string_view kClipSourceLabels[] = {"TRK INHERIT", "CLIP OVERRIDE"};

constexpr const char* kColumnIds[3] = {"seq.offset", "seq.retrigCount", "seq.retrigSpeed"};
constexpr core::model::LockSlot kColumnSlots[3] = {m2::kSlotOffset, m2::kSlotRetrigCount, m2::kSlotRetrigSpeed};
constexpr double kLongPressMs = 500;

constexpr RectF clipSlotRect(int slot0) noexcept
{
    const int col = slot0 & 3;
    const int row = (slot0 >> 2) & 3;
    return {24.0f + static_cast<float>(col) * 296.0f, 204.0f + static_cast<float>(row) * 70.0f, 288.0f, 64.0f};
}

enum class ClipPlayState : std::uint8_t
{
    Stopped = 0,
    Queued,
    Playing,
    Recording
};

void toast(ShellApi& shell, std::string_view text)
{
    ToastRequest t;
    t.text.assign(text);
    shell.showToast(std::move(t));
}

int segmentAt(RectF r, int count, float x, float y) noexcept
{
    if (! contains(r, x, y) || count <= 0)
        return -1;
    return std::clamp(static_cast<int>((x - r.x) / (r.w / static_cast<float>(count))), 0, count - 1);
}

// Undoable command extending a pattern to 128 steps (Pattern::enable128Steps) for pages 5..8.
class Enable128PatternCmd final : public core::Command
{
public:
    Enable128PatternCmd(int scene, int pattern, int nextLength)
        : scene_(scene), pattern_(pattern), nextLength_(nextLength)
    {
    }
    std::string_view label() const override { return "128 STEPS"; }
    void apply(core::model::Project& p) override
    {
        auto& pat = p.scenes[static_cast<std::size_t>(scene_ & 15)].patterns[static_cast<std::size_t>(pattern_ & 15)];
        if (nextLength_ > core::model::kSteps)
            pat.enable128Steps();
        pat.length = std::clamp(nextLength_, 1, core::model::kMaxSteps);
    }
    std::unique_ptr<core::Command> inverse(const core::model::Project& before) const override
    {
        const auto& pat =
            before.scenes[static_cast<std::size_t>(scene_ & 15)].patterns[static_cast<std::size_t>(pattern_ & 15)];
        return std::make_unique<Enable128PatternCmd>(scene_, pattern_, pat.length);
    }
    void collectChanges(core::ChangeSet& c) const override
    {
        c.add(core::commands::sequencer::patternPath(scene_, pattern_));
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, pattern_, nextLength_;
};

// Undoable command editing extended steps 64..127 (BAR 5..8) directly on Pattern::mutableStepAt.
class ExtendedPatternEditCmd final : public core::Command
{
public:
    ExtendedPatternEditCmd(int scene, int pattern, core::model::Pattern next, std::string_view label)
        : scene_(scene), pattern_(pattern), next_(std::move(next)), label_(label)
    {
    }
    std::string_view label() const override { return label_; }
    void apply(core::model::Project& p) override
    {
        p.scenes[static_cast<std::size_t>(scene_ & 15)].patterns[static_cast<std::size_t>(pattern_ & 15)] = next_;
    }
    std::unique_ptr<core::Command> inverse(const core::model::Project& before) const override
    {
        return std::make_unique<ExtendedPatternEditCmd>(
            scene_, pattern_,
            before.scenes[static_cast<std::size_t>(scene_ & 15)].patterns[static_cast<std::size_t>(pattern_ & 15)],
            label_);
    }
    void collectChanges(core::ChangeSet& c) const override
    {
        c.add(core::commands::sequencer::patternPath(scene_, pattern_));
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + sizeof(core::model::Pattern); }

private:
    int scene_, pattern_;
    core::model::Pattern next_;
    std::string_view label_;
};

// Undoable command updating a track's ClipSlot (ClipSoundSource::Track vs ClipSoundSource::Clip & active state).
class ClipSlotUpdateCmd final : public core::Command
{
public:
    ClipSlotUpdateCmd(int scene, int track, core::model::ClipSlot next)
        : scene_(scene), track_(track), next_(std::move(next))
    {
    }
    std::string_view label() const override { return "CLIP SOURCE"; }
    void apply(core::model::Project& p) override
    {
        p.scenes[static_cast<std::size_t>(scene_ & 15)].tracks[static_cast<std::size_t>(track_ & 15)].clipSlot = next_;
    }
    std::unique_ptr<core::Command> inverse(const core::model::Project& before) const override
    {
        const auto& prev =
            before.scenes[static_cast<std::size_t>(scene_ & 15)].tracks[static_cast<std::size_t>(track_ & 15)].clipSlot;
        return std::make_unique<ClipSlotUpdateCmd>(scene_, track_, prev);
    }
    void collectChanges(core::ChangeSet& c) const override
    {
        char buf[64];
        std::snprintf(buf, sizeof buf, "scene[%d].track[%d].clipSlot", scene_, track_);
        c.add(buf);
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, track_;
    core::model::ClipSlot next_;
};

class SequenceBody final : public Widget, public StripOwner
{
public:
    explicit SequenceBody(const WidgetArgs& a) noexcept : shell_(a.shell), state_(a.state)
    {
        for (int k = 0; k < 3; ++k)
            specs_[static_cast<std::size_t>(k)] = a.params != nullptr ? a.params->find(kColumnIds[k]) : nullptr;
        shiftSpec_ = a.params != nullptr ? a.params->find("seq.shift") : nullptr;
        areaSpec_ = a.params != nullptr ? a.params->find("seq.shiftArea") : nullptr;
        typeSpec_ = a.params != nullptr ? a.params->find("seq.triggerType") : nullptr;
        input::steps::setShownBar(0); // the body opens on BAR1
    }

    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    // The grid model now (also read by the tests).
    const StepGridModel& model(double nowMs) const
    {
        auto& m = model_;
        if (shell_ == nullptr || state_ == nullptr)
            return m;
        auto& s = m2::Session::instance();
        const int scene = state_->scene - 1, pattern = state_->pattern - 1, t = state_->selectedTrack;
        const auto& pat =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].patterns[static_cast<std::size_t>(pattern & 15)];
        const auto& seq =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].tracks[static_cast<std::size_t>((t - 1) & 15)].seq;
        m.track = t;
        m.length = std::clamp(pat.length, 1, core::model::kMaxSteps);
        const int bars = std::max(1, (m.length + 15) / 16);
        if (bar_ > bars)
            bar_ = bars;
        page_ = bar_ > 4 ? 1 : 0;
        m.bar = bar_;
        m.colour = theme::trackColour(m1::padColour(*shell_, t));
        m.muted = state_->tracks[static_cast<std::size_t>((t - 1) & 15)].muted;
        for (int n = 1; n <= 16; ++n)
        {
            const int stepIdx = firstStep() + n - 1;
            if (stepIdx < core::model::kSteps)
                m.cells[static_cast<std::size_t>(n - 1)] = s.cell(scene, pattern, t - 1, stepIdx);
            else
                m.cells[static_cast<std::size_t>(n - 1)] = cellFromPattern(pat, seq, t - 1, stepIdx);
        }
        const int pageStep = firstStep() % 64;
        m.targets = static_cast<std::uint16_t>(targets_[static_cast<std::size_t>(page_)] >> pageStep);
        const bool phase = std::fmod(nowMs, 500.0) < 250.0; // target marks flash at 2 Hz (UID-755)
        m.flashing = phase ? m.targets : 0;
        m.heldStep = state_->stepHeld;
        m.playStep = 0;
        m.playFraction = 0;
        const auto& feeds = shell_->feeds();
        const auto& ph = feeds.playhead();
        if (state_->playing && feeds.live() && ph.scene == scene && ph.pattern == pattern && ph.step / 16 == bar_ - 1)
        {
            m.playStep = ph.step % 16 + 1;
            const double steps = ph.ppq * 4.0;
            m.playFraction = static_cast<float>(steps - std::floor(steps));
        }
        else if (state_->playing && playStepOverride_ > 0)
            m.playStep = playStepOverride_;
        return m;
    }
    int bar() const noexcept { return bar_; }
    int page() const noexcept { return page_; }
    bool clipView() const noexcept { return clipView_; }
    std::uint64_t targets(int page01 = -1) const noexcept
    {
        const int p = page01 < 0 ? page_ : (page01 & 1);
        return targets_[static_cast<std::size_t>(p)];
    }
    int focus() const noexcept { return focus_; }
    void setPlayStepForTests(int n) noexcept { playStepOverride_ = n; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const_cast<SequenceBody*>(this)->sync(ctx.nowMs);
        if (clipView_)
        {
            drawClipView(dl, ctx);
            return;
        }
        const auto& m = model(ctx.nowMs);
        StepGrid::draw(dl, ctx, m);
        StepRuler::draw(dl, ctx, m);

        // Compact 44x52 margin toggles for 1-64 / 65-128 page & ClipSoundSource matrix
        Button::draw(
            dl, ctx, kPageBtn,
            {page_ == 0 ? "1-64" : "65+", page_ == 1 ? ButtonStyle::Primary : ButtonStyle::Plain, false, false, false});
        Button::draw(dl, ctx, kClipsBtn, {"CLIPS", ButtonStyle::Plain, false, false, false});

        SegmentedModel type{kTypes, triggerType(), 0, "TRIGGER TYPE", 0, focus_ == 0};
        Segmented::draw(dl, ctx, kTriggerType, type);
        const int totalBars = std::max(1, (m.length + 15) / 16);
        const int pageBars = std::clamp(totalBars - page_ * 4, 1, 4);
        const std::uint32_t disabledMask = static_cast<std::uint32_t>(0xF & ~((1u << pageBars) - 1));
        SegmentedModel bar{page_ == 0 ? std::span<const std::string_view>(kBarsPage0)
                                      : std::span<const std::string_view>(kBarsPage1),
                           (bar_ - 1) & 3,
                           disabledMask,
                           page_ == 0 ? "BAR (1-4)" : "BAR (5-8)",
                           0,
                           focus_ == 1};
        if (page_ == 0)
            bar.caption = "BAR"; // keeps exact sequence.svg caption when on page 0 (1-64)
        Segmented::draw(dl, ctx, kBar, bar);
        Button::draw(dl, ctx, kClear, {"CLEAR", ButtonStyle::Plain, false, pressed_ == 2, focus_ == 2, "TRIGGERS"});
        Button::draw(dl, ctx, kQuantize, {"QUANTIZE", ButtonStyle::Plain, false, pressed_ == 3, focus_ == 3});
    }

    bool dirty(double) const override
    {
        if (clipView_)
            return true;
        return targets_[0] != 0 || targets_[1] != 0 || (state_ != nullptr && state_->playing);
    }

    bool handle(const io::ControlEvent& e, UiContext& ctx) override
    {
        if (shell_ == nullptr || state_ == nullptr)
            return false;
        if (clipView_)
            return handleClipView(e);

        if (io::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
        {
            stepKey(io::indexOf(e.control), e.kind == Kind::Press);
            return true;
        }
        if (e.kind == Kind::Press && e.control >= io::Control::Bar1 && e.control <= io::Control::Bar4)
        {
            const int b = static_cast<int>(e.control) - static_cast<int>(io::Control::Bar1) + 1;
            if (state_->shift)
                selectBar(b + 4, true); // SHIFT + BAR 1..4 -> BAR 5..8 (steps 65..128)
            else
                selectBar(page_ * 4 + b, false);
            return true;
        }
        if (e.control == io::Control::Selector && e.kind == Kind::Turn)
        {
            focus_ = std::clamp(focus_ + e.value, 0, 3); // TRIGGER TYPE -> BAR -> CLEAR -> QUANTIZE
            return true;
        }
        if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(focus_, -1);
            return true;
        }
        if (touch::isTouch(e))
            return touchAt(e, ctx);
        return false;
    }

private:
    int firstStep() const noexcept { return (bar_ - 1) * 16; }

    static StepCellView cellFromPattern(const core::model::Pattern& pat, const core::model::TrackSequencerSettings& seq,
                                        int track0, int step) noexcept
    {
        StepCellView v;
        if (step < 0 || step >= core::model::kMaxSteps)
            return v;
        const auto& c = pat.stepAt(step, track0);
        if (c.trigger != core::model::Step::kEmpty)
            v.kind = c.triggerType == core::model::TriggerType::Full   ? StepKind::Full
                     : c.triggerType == core::model::TriggerType::Half ? StepKind::Half
                                                                       : StepKind::Param;
        v.locked = c.lockIndex != core::model::Step::kNoLocks;
        v.offset24 =
            static_cast<int>(std::lround(m2::lockValue(pat, c, m2::kSlotOffset, static_cast<float>(seq.offset))));
        v.retrigCount = static_cast<int>(
            std::lround(m2::lockValue(pat, c, m2::kSlotRetrigCount, static_cast<float>(seq.retriggerCount))));
        v.retrigSpeed = static_cast<int>(
            std::lround(m2::lockValue(pat, c, m2::kSlotRetrigSpeed, static_cast<float>(seq.retriggerSpeed))));
        return v;
    }

    int triggerType() const noexcept
    {
        return typeSpec_ != nullptr ? static_cast<int>(std::lround(shell_->values().get(*typeSpec_, 0))) : 0;
    }
    core::model::TriggerType entryType() const noexcept
    {
        const int t = triggerType();
        return t == 1   ? core::model::TriggerType::Half
               : t == 2 ? core::model::TriggerType::LockOnly
                        : core::model::TriggerType::Full;
    }

    // --- step keys / cells ---
    void stepKey(int n, bool down)
    {
        if (down)
        {
            pressStep_ = n;
            for (int k = 0; k < 3; ++k)
                pressLocked_[static_cast<std::size_t>(k)] = lockNow(k, n, pressLock_[static_cast<std::size_t>(k)]);
            return;
        }
        if (n != pressStep_)
            return;
        pressStep_ = 0;
        for (int k = 0; k < 3; ++k) // hold + turn made a lock: no target toggle (UID-759)
        {
            float v = 0;
            const bool locked = lockNow(k, n, v);
            if (locked != pressLocked_[static_cast<std::size_t>(k)] ||
                (locked && v != pressLock_[static_cast<std::size_t>(k)]))
                return;
        }
        toggleTarget(n);
    }
    bool lockNow(int k, int n, float& v) const
    {
        const auto* spec = specs_[static_cast<std::size_t>(k)];
        return spec != nullptr && shell_->values().lockOf(*spec, state_->trackScope(), n, v);
    }
    void toggleTarget(int n)
    {
        const int absStep = firstStep() + n - 1;
        const int p = absStep >= 64 ? 1 : 0;
        targets_[static_cast<std::size_t>(p)] ^= std::uint64_t{1} << (absStep & 63);
    }

    void togglePage128()
    {
        const int scene = state_->scene - 1, pattern = state_->pattern - 1;
        auto& s = m2::Session::instance();
        if (page_ == 0)
        {
            if (s.patternLength(scene, pattern) <= core::model::kSteps)
                s.execute(std::make_unique<Enable128PatternCmd>(scene, pattern, core::model::kMaxSteps));
            page_ = 1;
            selectBar(5, true);
        }
        else
        {
            page_ = 0;
            selectBar(1, false);
        }
    }

    void selectBar(int b, bool expandIfNeeded)
    {
        const int scene = state_->scene - 1, pattern = state_->pattern - 1;
        auto& s = m2::Session::instance();
        int len = s.patternLength(scene, pattern);
        if (expandIfNeeded && b > 4 && len <= core::model::kSteps)
        {
            s.execute(std::make_unique<Enable128PatternCmd>(scene, pattern, core::model::kMaxSteps));
            len = s.patternLength(scene, pattern);
        }
        const int bars = std::clamp((len + 15) / 16, 1, 8);
        if (b >= 1 && b <= bars)
        {
            bar_ = b; // bars past the length stay disabled (UID-754)
            page_ = bar_ > 4 ? 1 : 0;
            input::steps::setShownBar((b - 1) & 3);
        }
    }

    // --- bottom row ---
    void activate(int control, int segment)
    {
        switch (control)
        {
        case 0:
            if (typeSpec_ != nullptr)
                shell_->values().set(*typeSpec_, 0,
                                     static_cast<float>(segment >= 0 ? segment : (triggerType() + 1) % 3));
            break;
        case 1:
        {
            const int totalBars = std::clamp(
                (m2::Session::instance().patternLength(state_->scene - 1, state_->pattern - 1) + 15) / 16, 1, 8);
            if (segment >= 0)
                selectBar(page_ * 4 + segment + 1, false);
            else
                selectBar((bar_ % totalBars) + 1, false);
            break;
        }
        case 2:
            askClear();
            break;
        case 3:
            quantize();
            break;
        default:
            break;
        }
        focus_ = control;
    }

    // The steps an action works on: the targets of the shown bar, else every step of the bar.
    int barSteps(std::array<int, 16>& out, bool targetsOnly) const
    {
        int count = 0;
        const int p = firstStep() >= 64 ? 1 : 0;
        for (int n = 0; n < 16; ++n)
        {
            const int s = firstStep() + n;
            if (! targetsOnly || ((targets_[static_cast<std::size_t>(p)] >> (s & 63)) & 1u) != 0)
                out[static_cast<std::size_t>(count++)] = s;
        }
        return count;
    }

    void askClear()
    {
        auto& s = m2::Session::instance();
        const int scene = state_->scene - 1, pattern = state_->pattern - 1, track = state_->selectedTrack - 1;
        const auto& pat =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].patterns[static_cast<std::size_t>(pattern & 15)];
        std::array<int, 16> steps{};
        const int p = firstStep() >= 64 ? 1 : 0;
        const bool onlyTargets = ((targets_[static_cast<std::size_t>(p)] >> (firstStep() & 63)) & 0xFFFFu) != 0;
        const int count = barSteps(steps, onlyTargets);
        int triggers = 0;
        std::vector<int> list;
        for (int i = 0; i < count; ++i)
        {
            const int stepIdx = steps[static_cast<std::size_t>(i)];
            if (pat.stepAt(stepIdx, track).trigger != core::model::Step::kEmpty)
            {
                ++triggers;
                list.push_back(stepIdx);
            }
        }
        if (triggers == 0)
        {
            toast(*shell_, "No triggers to clear");
            return;
        }
        char line[96];
        std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, bar %d?", triggers, triggers == 1 ? "" : "s",
                      track + 1, bar_);
        MessageRequest r;
        r.icon = glyph::Kind::Caution;
        r.title = "CLEAR TRIGGERS";
        r.lines = {line};
        r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"CLEAR", ButtonStyle::Destructive}};
        r.defaultButton = 0;
        r.onResult = [scene, pattern, track, list](int button)
        {
            if (button != 1)
                return;
            auto& session = m2::Session::instance();
            if (! list.empty() && list.front() < core::model::kSteps)
            {
                session.execute(core::commands::sequencer::clearTriggers(scene, pattern, track, list));
            }
            else
            {
                auto patCopy = session.project()
                                   .scenes[static_cast<std::size_t>(scene & 15)]
                                   .patterns[static_cast<std::size_t>(pattern & 15)];
                for (int st : list)
                {
                    auto& cell = patCopy.mutableStepAt(st, track);
                    cell.trigger = core::model::Step::kEmpty;
                    cell.value2 = core::model::Step::kNoValue2;
                    cell.lockIndex = core::model::Step::kNoLocks;
                }
                session.execute(
                    std::make_unique<ExtendedPatternEditCmd>(scene, pattern, std::move(patCopy), "CLEAR TRIGGERS"));
            }
        };
        shell_->showMessage(std::move(r));
    }

    void quantize()
    {
        auto& s = m2::Session::instance();
        const int scene = state_->scene - 1, pattern = state_->pattern - 1, track = state_->selectedTrack - 1;
        const auto& pat =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].patterns[static_cast<std::size_t>(pattern & 15)];
        const auto& seq =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].tracks[static_cast<std::size_t>(track & 15)].seq;
        std::array<int, 16> steps{};
        const int p = firstStep() >= 64 ? 1 : 0;
        const bool onlyTargets = ((targets_[static_cast<std::size_t>(p)] >> (firstStep() & 63)) & 0xFFFFu) != 0;
        const int count = barSteps(steps, onlyTargets);
        int moved = 0;
        for (int i = 0; i < count; ++i)
        {
            const auto c = cellFromPattern(pat, seq, track, steps[static_cast<std::size_t>(i)]);
            moved += c.kind != StepKind::Empty && c.offset24 != 0 ? 1 : 0;
        }
        if (firstStep() < core::model::kSteps)
        {
            s.execute(core::commands::sequencer::quantizeOffsets(
                scene, pattern, track, std::span<const int>(steps.data(), static_cast<std::size_t>(count)), 1.0f));
        }
        char text[48];
        std::snprintf(text, sizeof text, "Quantized %d trigger%s", moved, moved == 1 ? "" : "s");
        toast(*shell_, text);
    }

    // ---- ClipSoundSource Launch Grid ----
    void drawClipView(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const int scene0 = (state_->scene - 1) & 15;
        const int track0 = (state_->selectedTrack - 1) & 15;
        const auto& proj = m2::Session::instance().project();
        const auto& tr = proj.scenes[static_cast<std::size_t>(scene0)].tracks[static_cast<std::size_t>(track0)];
        const std::uint32_t trCol = theme::trackColour(m1::padColour(*shell_, state_->selectedTrack));

        dl.fill(StepGrid::kPanel, p.surface1, tk::radiusM);
        dl.stroke(StepGrid::kPanel, trCol, 1.5f, tk::radiusM);

        clipHeader_.format("TRACK %02d · CLIP LAUNCH MATRIX · SPLIT 8+8", state_->selectedTrack);
        dl.text(32, 176, Align::Left, TextStyleId::Title, p.text1, clipHeader_.view());

        const bool overrideMode = tr.clipSlot.soundSource == core::model::ClipSoundSource::Clip;
        Button::draw(dl, ctx, kClipSrcToggleTop,
                     {overrideMode ? "SRC: CLIP OVERRIDE" : "SRC: TRACK INHERIT",
                      overrideMode ? ButtonStyle::Primary : ButtonStyle::Plain, false, false, false});
        Button::draw(dl, ctx, kClipsBtn, {"STEPS", ButtonStyle::Plain, false, false, false});

        const bool blink = theme::blinkOn(ctx.nowMs, tk::motionBlinkFastMs);
        for (int slot = 0; slot < 16; ++slot)
        {
            const RectF r = clipSlotRect(slot);
            const bool selected = (slot == selectedClip_);
            const auto st = clipStates_[static_cast<std::size_t>(track0)][static_cast<std::size_t>(slot)];
            const bool groupB = slot >= 8;

            dl.fill(r, selected ? p.surface3 : p.surface2, tk::radiusS);
            dl.stroke(r,
                      st == ClipPlayState::Playing     ? p.play
                      : st == ClipPlayState::Recording ? p.rec
                      : st == ClipPlayState::Queued    ? p.warn
                      : selected                       ? p.accent
                                                       : (groupB ? theme::withOpacity(p.warn, 0.45f) : p.border),
                      selected ? 2.0f : 1.0f, tk::radiusS);

            char idBuf[16];
            std::snprintf(idBuf, sizeof idBuf, "%s%d", groupB ? "B" : "A", (slot & 7) + 1);
            dl.text(r.x + 10.0f, r.y + 18.0f, Align::Left, TextStyleId::Caption, groupB ? p.warn : trCol, idBuf);

            const std::string_view srcTag = overrideMode && selected ? "CLIP SRC" : "TRK SRC";
            dl.text(r.x + 56.0f, r.y + 18.0f, Align::Left, TextStyleId::Caption,
                    overrideMode && selected ? p.accent : p.text3, srcTag);

            std::string_view statusText = "STOPPED";
            std::uint32_t statusColor = p.text3;
            std::uint32_t badgeFill = p.surface1;
            if (st == ClipPlayState::Playing)
            {
                statusText = "PLAYING";
                statusColor = p.play;
                badgeFill = theme::withOpacity(p.play, 0.22f);
            }
            else if (st == ClipPlayState::Queued)
            {
                statusText = "QUEUED";
                statusColor = blink ? p.warn : p.text2;
                badgeFill = theme::withOpacity(p.warn, blink ? 0.28f : 0.12f);
            }
            else if (st == ClipPlayState::Recording)
            {
                statusText = "RECORDING";
                statusColor = p.rec;
                badgeFill = theme::withOpacity(p.rec, 0.28f);
            }
            dl.fill({r.right() - 96.0f, r.y + 8.0f, 88.0f, 20.0f}, badgeFill, tk::radiusXs);
            dl.text(r.right() - 52.0f, r.y + 19.0f, Align::Centre, TextStyleId::Caption, statusColor, statusText);

            char nameBuf[28];
            if (selected && ! tr.clipSlot.name.empty())
                std::snprintf(nameBuf, sizeof nameBuf, "%s", tr.clipSlot.name.c_str());
            else
                std::snprintf(nameBuf, sizeof nameBuf, "CLIP %02d (%s)", slot + 1, groupB ? "GRP B" : "GRP A");
            dl.text(r.x + 10.0f, r.y + 46.0f, Align::Left, TextStyleId::Label, p.text1, nameBuf);
        }

        Segmented::draw(dl, ctx, kClipQuant, {kClipQuantLabels, clipQuantize_, 0, "LAUNCH QUANTIZE", 0, false});
        Segmented::draw(dl, ctx, kClipSource,
                        {kClipSourceLabels, overrideMode ? 1 : 0, 0, "CLIP SOUND SOURCE", 0, false});
        Button::draw(dl, ctx, kClipStopAll, {"STOP ALL", ButtonStyle::Destructive, false, false, false});
        Button::draw(dl, ctx, kClipBackSteps, {"STEPS 1-128", ButtonStyle::Plain, false, false, false});
    }

    bool handleClipView(const io::ControlEvent& e)
    {
        const int track0 = (state_->selectedTrack - 1) & 15;
        if (io::isPad(e.control) && e.kind == Kind::Press)
        {
            launchOrToggleClip(track0, io::indexOf(e.control) - 1);
            return true;
        }
        if (e.control == io::Control::Selector && e.kind == Kind::Turn)
        {
            selectedClip_ = (selectedClip_ + e.value + 16) & 15;
            return true;
        }
        if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
        {
            launchOrToggleClip(track0, selectedClip_);
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (contains(kClipsBtn, x, y) || contains(kClipBackSteps, x, y))
        {
            clipView_ = false;
            return true;
        }
        if (contains(kClipSrcToggleTop, x, y))
        {
            toggleClipSoundSource();
            return true;
        }
        if (const int q = segmentAt(kClipQuant, 4, x, y); q >= 0)
        {
            clipQuantize_ = q;
            return true;
        }
        if (const int src = segmentAt(kClipSource, 2, x, y); src >= 0)
        {
            setClipSoundSource(src == 1 ? core::model::ClipSoundSource::Clip : core::model::ClipSoundSource::Track);
            return true;
        }
        if (contains(kClipStopAll, x, y))
        {
            clipStates_[static_cast<std::size_t>(track0)].fill(ClipPlayState::Stopped);
            syncClipModelActive(false);
            return true;
        }
        for (int slot = 0; slot < 16; ++slot)
        {
            if (contains(clipSlotRect(slot), x, y))
            {
                selectedClip_ = slot;
                launchOrToggleClip(track0, slot);
                return true;
            }
        }
        return contains(bounds(), x, y);
    }

    void launchOrToggleClip(int track0, int slot)
    {
        auto& row = clipStates_[static_cast<std::size_t>(track0)];
        auto& st = row[static_cast<std::size_t>(slot)];
        if (st == ClipPlayState::Playing || st == ClipPlayState::Recording || st == ClipPlayState::Queued)
        {
            st = ClipPlayState::Stopped;
            syncClipModelActive(false);
            return;
        }
        if (state_->recArmed || state_->samplerRec)
        {
            st = ClipPlayState::Recording;
            syncClipModelActive(true);
            return;
        }
        if (clipQuantize_ == 0 || ! state_->playing)
        {
            // Exclusive within same Split 8+8 group (A: 0..7, B: 8..15)
            const int gBase = (slot < 8) ? 0 : 8;
            for (int i = gBase; i < gBase + 8; ++i)
                if (row[static_cast<std::size_t>(i)] == ClipPlayState::Playing)
                    row[static_cast<std::size_t>(i)] = ClipPlayState::Stopped;
            st = ClipPlayState::Playing;
            syncClipModelActive(true);
        }
        else
        {
            st = ClipPlayState::Queued;
        }
    }

    void toggleClipSoundSource()
    {
        const int scene0 = (state_->scene - 1) & 15;
        const int track0 = (state_->selectedTrack - 1) & 15;
        auto& s = m2::Session::instance();
        const auto cur =
            s.project().scenes[static_cast<std::size_t>(scene0)].tracks[static_cast<std::size_t>(track0)].clipSlot;
        setClipSoundSource(cur.soundSource == core::model::ClipSoundSource::Clip ? core::model::ClipSoundSource::Track
                                                                                 : core::model::ClipSoundSource::Clip);
    }

    void setClipSoundSource(core::model::ClipSoundSource mode)
    {
        const int scene0 = (state_->scene - 1) & 15;
        const int track0 = (state_->selectedTrack - 1) & 15;
        auto& s = m2::Session::instance();
        auto next =
            s.project().scenes[static_cast<std::size_t>(scene0)].tracks[static_cast<std::size_t>(track0)].clipSlot;
        next.soundSource = mode;
        s.execute(std::make_unique<ClipSlotUpdateCmd>(scene0, track0, std::move(next)));
    }

    void syncClipModelActive(bool active)
    {
        const int scene0 = (state_->scene - 1) & 15;
        const int track0 = (state_->selectedTrack - 1) & 15;
        auto& s = m2::Session::instance();
        auto next =
            s.project().scenes[static_cast<std::size_t>(scene0)].tracks[static_cast<std::size_t>(track0)].clipSlot;
        if (next.active == active)
            return;
        next.active = active;
        s.execute(std::make_unique<ClipSlotUpdateCmd>(scene0, track0, std::move(next)));
    }

    bool touchAt(const io::ControlEvent& e, UiContext&)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (e.value == touch::kUp)
        {
            if (touchStep_ > 0)
            {
                if (heldByTouch_)
                {
                    if (state_->stepHeld == touchStep_)
                        state_->stepHeld = 0;
                }
                else
                    toggleTarget(touchStep_);
            }
            touchStep_ = 0;
            heldByTouch_ = false;
            pressed_ = -1;
            return true;
        }
        if (e.value != touch::kDown)
            return false;
        if (contains(kPageBtn, x, y))
        {
            togglePage128();
            return true;
        }
        if (contains(kClipsBtn, x, y))
        {
            clipView_ = true;
            return true;
        }
        if (const int n = StepGrid::stepAt(x, y); n > 0)
        {
            touchStep_ = n;
            touchAtMs_ = e.timeMs;
            heldByTouch_ = false;
            return true;
        }
        if (const int seg = segmentAt(kTriggerType, 3, x, y); seg >= 0)
            activate(0, seg);
        else if (const int b = segmentAt(kBar, 4, x, y); b >= 0)
            activate(1, b);
        else if (contains(kClear, x, y))
        {
            pressed_ = 2;
            activate(2, -1);
        }
        else if (contains(kQuantize, x, y))
        {
            pressed_ = 3;
            activate(3, -1);
        }
        else
            return false;
        return true;
    }

    // --- per frame: long-press hold + quantized clip advance ---
    void sync(double nowMs)
    {
        if (shell_ == nullptr || state_ == nullptr)
            return;
        if (touchStep_ > 0 && ! heldByTouch_ && nowMs - touchAtMs_ >= kLongPressMs)
        {
            heldByTouch_ = true;
            state_->stepHeld = touchStep_; // a long-press holds the step (sequence.md "Interactions")
        }
        const auto& feeds = shell_->feeds();
        const auto& ph = feeds.playhead();
        if (state_->playing && feeds.live() && ph.step != lastPlayStep_)
        {
            lastPlayStep_ = ph.step;
            const int quantDiv = clipQuantize_ == 1 ? 1 : (clipQuantize_ == 2 ? 4 : 16);
            if (clipQuantize_ > 0 && (ph.step % quantDiv) == 0)
            {
                for (int t = 0; t < 16; ++t)
                {
                    auto& row = clipStates_[static_cast<std::size_t>(t)];
                    for (int s = 0; s < 16; ++s)
                    {
                        if (row[static_cast<std::size_t>(s)] == ClipPlayState::Queued)
                        {
                            const int gBase = (s < 8) ? 0 : 8;
                            for (int i = gBase; i < gBase + 8; ++i)
                                if (row[static_cast<std::size_t>(i)] == ClipPlayState::Playing)
                                    row[static_cast<std::size_t>(i)] = ClipPlayState::Stopped;
                            row[static_cast<std::size_t>(s)] = ClipPlayState::Playing;
                        }
                    }
                }
            }
        }
    }

    // --- the knob strip (StripOwner): columns 1–3 on the targets, SHIFT ---
public:
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        const std::uint64_t tmask = targets_[static_cast<std::size_t>(page_)];
        if (column > 2 || tmask == 0 || shell_ == nullptr || state_ == nullptr || state_->stepHeld > 0)
            return;
        float first = 0;
        bool mixed = false;
        int n = 0;
        const int baseStep = page_ * 64;
        for (int i = 0; i < 64; ++i)
            if ((tmask >> i & 1u) != 0)
            {
                const float v = targetValue(column, baseStep + i);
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
            const int len = c.spec->formatValue(first, columnText_[column], sizeof columnText_[column]);
            c.valueText = std::string_view(columnText_[column], static_cast<std::size_t>(std::max(0, len)));
        }
    }
    long long stripSteps(int column, const core::ParamSpec& spec, bool fine) const override
    {
        if (column <= 2)
            return EncoderAccel::stepsOf(spec, fine);
        return column == 3 && shiftSpec_ != nullptr ? 0 : -1; // SHIFT moves the steps one place per detent
    }
    bool stripTurn(int column, const core::ParamSpec& spec, int detents, bool fine) override
    {
        if (shell_ == nullptr || state_ == nullptr || state_->stepHeld > 0)
            return false; // hold + turn: the shell writes the held step's lock
        const int scene = state_->scene - 1, pattern = state_->pattern - 1, track = state_->selectedTrack - 1;
        auto& s = m2::Session::instance();
        if (column == 3 && shiftSpec_ != nullptr) // SHIFT (SEQ-036)
        {
            const bool all =
                areaSpec_ == nullptr || std::lround(shell_->values().get(*areaSpec_, state_->trackScope())) != 0;
            s.execute(core::perf::shiftSteps(scene, pattern, track,
                                             all ? core::perf::ShiftArea::All : core::perf::ShiftArea::Bar,
                                             (bar_ - 1) & 3, detents));
            return true;
        }
        const std::uint64_t tmask = targets_[static_cast<std::size_t>(page_)];
        if (column > 2 || tmask == 0)
            return false; // no target: the shell edits the track value
        const auto id = shell_->params().idOf(spec.id);
        if (! id)
            return true;
        // The targets' new values: OFF SET relative to each target's own, counts and speeds stepped from the first.
        std::array<float, 64> next{};
        float first = 0;
        bool seen = false;
        const int baseStep = page_ * 64;
        for (int i = 0; i < 64; ++i)
            if ((tmask >> i & 1u) != 0)
            {
                const float own = targetValue(column, baseStep + i);
                if (! seen)
                    first = own, seen = true;
                next[static_cast<std::size_t>(i)] = spec.step(column == 0 ? own : first, detents, fine);
            }
        if (page_ == 0)
        {
            std::vector<std::unique_ptr<core::Command>> cmds;
            std::uint64_t done = 0;
            for (int i = 0; i < 64; ++i)
            {
                if ((tmask >> i & 1u) == 0 || (done >> i & 1u) != 0)
                    continue;
                std::uint64_t mask = 0; // every target that gets the same value: one setStepsParam
                for (int j = i; j < 64; ++j)
                    if ((tmask >> j & 1u) != 0 &&
                        next[static_cast<std::size_t>(j)] == next[static_cast<std::size_t>(i)])
                        mask |= std::uint64_t{1} << j;
                done |= mask;
                if (auto cmd = core::perf::setStepsParam(scene, pattern, track, mask, *id,
                                                         next[static_cast<std::size_t>(i)], shell_->params()))
                    cmds.push_back(std::move(cmd));
            }
            if (cmds.size() == 1)
                s.execute(std::move(cmds.front()));
            else if (! cmds.empty())
            {
                auto group = std::make_unique<core::CommandGroup>(std::string(spec.label));
                for (auto& c : cmds)
                    group->add(std::move(c));
                s.execute(std::move(group));
            }
        }
        return true;
    }

private:
    // Step i's value of column k: its lock, else the track value of the model (SEQ-038; as M2Session::cell).
    float targetValue(int k, int step) const
    {
        auto& s = m2::Session::instance();
        const int scene = state_->scene - 1, pattern = state_->pattern - 1, track = state_->selectedTrack - 1;
        const auto& pat =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].patterns[static_cast<std::size_t>(pattern & 15)];
        const auto& cell = pat.stepAt(step, track);
        const auto& seq =
            s.project().scenes[static_cast<std::size_t>(scene & 15)].tracks[static_cast<std::size_t>(track & 15)].seq;
        const int base = k == 0 ? seq.offset : (k == 1 ? seq.retriggerCount : seq.retriggerSpeed);
        return m2::lockValue(pat, cell, kColumnSlots[k], static_cast<float>(base));
    }

    ShellApi* shell_;
    UiState* state_;
    std::array<const core::ParamSpec*, 3> specs_{};
    const core::ParamSpec *shiftSpec_ = nullptr, *areaSpec_ = nullptr, *typeSpec_ = nullptr;
    mutable StepGridModel model_{};
    mutable int bar_ = 1;
    mutable int page_ = 0; // 0 = BAR 1..4 (steps 1..64), 1 = BAR 5..8 (steps 65..128)
    bool clipView_ = false;
    int clipQuantize_ = 3; // BAR
    int selectedClip_ = 0;
    std::array<std::array<ClipPlayState, 16>, 16> clipStates_{};
    std::array<std::uint64_t, 2> targets_{};
    int focus_ = 0; // TRIGGER TYPE has the focus on entry (mockup)
    int pressed_ = -1;
    int pressStep_ = 0;
    std::array<bool, 3> pressLocked_{};
    std::array<float, 3> pressLock_{};
    int touchStep_ = 0;
    double touchAtMs_ = 0;
    bool heldByTouch_ = false;
    int lastPlayStep_ = -1;
    mutable FixedText<64> clipHeader_{};
    mutable char columnText_[3][24]{};
    int playStepOverride_ = 0;
};

std::unique_ptr<Widget> makeSequenceBody(const ScreenSpec&, const WidgetArgs& a)
{
    return std::make_unique<SequenceBody>(a);
}
} // namespace

// Test access (tests/snapshot/m2): the SEQUENCE body's grid model, 128-step pages, and ClipSoundSource view.
const StepGridModel* sequenceModel(Widget* body, double nowMs)
{
    auto* b = dynamic_cast<SequenceBody*>(body);
    return b != nullptr ? &b->model(nowMs) : nullptr;
}
std::uint64_t sequenceTargets(Widget* body)
{
    auto* b = dynamic_cast<SequenceBody*>(body);
    return b != nullptr ? b->targets() : 0;
}
std::uint64_t sequenceTargetsPage(Widget* body, int page01)
{
    auto* b = dynamic_cast<SequenceBody*>(body);
    return b != nullptr ? b->targets(page01) : 0;
}
int sequencePage(Widget* body)
{
    auto* b = dynamic_cast<SequenceBody*>(body);
    return b != nullptr ? b->page() : 0;
}
int sequenceBar(Widget* body)
{
    auto* b = dynamic_cast<SequenceBody*>(body);
    return b != nullptr ? b->bar() : 0;
}
bool sequenceClipView(Widget* body)
{
    auto* b = dynamic_cast<SequenceBody*>(body);
    return b != nullptr && b->clipView();
}
void sequencePlayStep(Widget* body, int n)
{
    if (auto* b = dynamic_cast<SequenceBody*>(body))
        b->setPlayStepForTests(n);
}
} // namespace ui

APP_REGISTER_WIDGET("StepGrid", &ui::makeSequenceBody);
APP_REGISTER_SCREEN((ui::ScreenSpec{
    .id = "track.sequence",
    .title = "SEQUENCE",
    .parent = "track.menu",
    .body = ui::BodyTemplate::Grid,
    .contextBar = ui::ContextBarKind::TrackContext,
    .rail = {},
    .bodyComponent = "StepGrid",
    .strip = {"SEQUENCE",
              {"seq.offset", "seq.retrigCount", "seq.retrigSpeed", "seq.shift", "seq.shiftArea", "seq.transpose"},
              1u << 3}})); // separator before column 4 (KnobStrip groupMask)
