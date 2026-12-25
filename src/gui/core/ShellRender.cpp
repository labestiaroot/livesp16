#include "gui/core/ShellInternal.h"

#include "gui/core/Timing.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Toast.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using namespace shell_detail;

bool focusedModChanged(const viewmodel::FocusedModSnapshot* cur, bool prevHas,
                       const viewmodel::FocusedModSnapshot& prev) noexcept
{
    if ((cur != nullptr) != prevHas)
        return true;
    if (cur == nullptr)
        return false;
    if (cur->valid != prev.valid)
        return true;
    if (cur->valid == 0)
        return false;
    if (cur->rack != prev.rack || cur->track != prev.track || cur->fxSlot != prev.fxSlot ||
        cur->trackMask != prev.trackMask || cur->rackMask != prev.rackMask || cur->fxMask != prev.fxMask)
        return true;
    for (std::size_t i = 0; i < cur->trackVal01.size(); ++i)
        if (((cur->trackMask >> static_cast<unsigned>(i)) & 1u) != 0u &&
            std::fabs(cur->trackVal01[i] - prev.trackVal01[i]) > 1e-4f)
            return true;
    for (std::size_t i = 0; i < cur->rackVal01.size(); ++i)
        if (((static_cast<unsigned>(cur->rackMask) >> static_cast<unsigned>(i)) & 1u) != 0u &&
            std::fabs(cur->rackVal01[i] - prev.rackVal01[i]) > 1e-4f)
            return true;
    for (std::size_t i = 0; i < cur->fxVal01.size(); ++i)
        if (((static_cast<unsigned>(cur->fxMask) >> static_cast<unsigned>(i)) & 1u) != 0u &&
            std::fabs(cur->fxVal01[i] - prev.fxVal01[i]) > 1e-4f)
            return true;
    return false;
}
} // namespace

void Shell::updateFrameModels(double nowMs)
{
    const auto& s = nav_.current();
    // DSP / CPU USAGE: Bootstrap populates state_.cpu ("DSP 37%", "CPU 12%", "DSP 37% CPU 12%") and state_.cpuHigh;
    // when empty and a standalone dspLoad_ source is wired, fall back to sampling it here.
    std::string_view cpuText = state_.cpu.view();
    bool cpuHigh = state_.cpuHigh;
    if (cpuText.empty() && dspLoad_ && dspShown())
    {
        if (! dspShown_)
        {
            dsp_ = dspLoad_(); // drops the load gathered while the readout was off
            dspSampledMs_ = nowMs;
            dspHigh_ = false;
            dspText_.set("--");
        }
        else if (nowMs - dspSampledMs_ >= kDspIntervalMs)
        {
            dspSampledMs_ = nowMs;
            const DspLoad d = dspLoad_();
            // P1-14: UiSync is the sole owner of the >= 80% DSP warn threshold; Shell never duplicates it.
            dspHigh_ = state_.dspBudgetWarned || state_.cpuHigh || d.xruns != dsp_.xruns;
            dsp_ = d;
            if (d.load >= 0)
                dspText_.format("%d%%", static_cast<int>(std::lround(std::min(d.load, 9.99f) * 100.0f)));
            else
                dspText_.set("--");
        }
        dspShown_ = true;
        cpuText = dspText_.view();
        cpuHigh = dspHigh_;
    }
    else
        dspShown_ = false;
    drawnCpu_ = state_.cpu;
    drawnCpuHigh_ = state_.cpuHigh;
    const bool idleSleepNow = idleSleepActive(state_);
    drawnIdleSleep_ = idleSleepNow;
    StatusRowModel srm{};
    srm.breadcrumb = nav_.breadcrumb();
    srm.playing = state_.playing;
    srm.recArmed = state_.recArmed || state_.samplerRec;
    srm.midiInAtMs = state_.midiInAtMs;
    srm.midiOutAtMs = state_.midiOutAtMs;
    srm.syncBadge = state_.syncBadge;
    srm.syncLost = state_.syncLost;
    srm.dsp = cpuText;
    srm.dspHigh = cpuHigh;
    srm.padMute = state_.padMuteView;
    srm.muteMode = muteModeSummary();
    srm.idleSleep = idleSleepNow;
    if (const auto* hw = viewAs<viewmodel::HardwareSurfaceState>(viewmodel::kSurfaceStateView); hw != nullptr)
    {
        srm.hasSurfaceState = true;
        srm.padMode = hw->padMode;
        srm.heldPadMode = hw->heldPadMode;
        srm.modeHoldActive = hw->modeHoldActive != 0;
        srm.modeHoldProgress = hw->modeHoldProgress;
        srm.stripMode = hw->stripMode;
        srm.stripTouched = hw->stripTouched != 0;
        srm.stripPosition = hw->stripPosition;
        srm.padsCaptured = hw->padsCaptured != 0;
        srm.globalRackPads = hw->globalRackPads != 0;
        drawnHasSurfaceState_ = true;
        drawnSurfaceState_ = *hw;
    }
    else
    {
        drawnHasSurfaceState_ = false;
        drawnSurfaceState_ = {};
    }
    statusRow_.set(srm);
    drawnPadMuteView_ = state_.padMuteView;
    ContextBarModel cb = contextBar_.model();
    cb.kind = s.contextBar;
    bool projectPage = false;
    for (const auto id : nav_.path())
        projectPage |= id == kProject;
    cb.back =
        s.contextBar == ContextBarKind::TrackContext || s.contextBar == ContextBarKind::TrackTypeBypass || projectPage;
    cb.bpm = state_.bpm.view();
    cb.quantize = state_.quantize.view();
    static_assert(base::kScenes <= 99, "scene labels use %02d");
    sceneText_.format("%02d", state_.scene);
    patternText_.format("%02d", state_.pattern);
    cb.scene = sceneText_.view();
    cb.pattern = patternText_.view();
    cb.position = state_.position.view();
    cb.playing = state_.playing;
    cb.activeDevices = state_.activeDeviceCount;
    cb.xyFxActive = state_.xyFxActive;
    cb.menuSelected = -1;
    for (const auto id : nav_.path())
    {
        if (id == kMixer)
            cb.menuSelected = 0;
        else if (id == kDeviceMatrix || id == kDeviceFx)
            cb.menuSelected = 1;
        else if (id == kArranger)
            cb.menuSelected = 2;
        else if (id == kUtility)
            cb.menuSelected = 3;
    }
    const auto& tr = state_.selected();
    cb.track = state_.selectedTrack;
    cb.trackName = tr.name;
    cb.typeBadge = tr.typeBadge;
    // TRACK MENU (UI-225): the type's full name; the badges stay short.
    cb.trackType = tr.typeBadge == "SMPL"   ? std::string_view("SAMPLE")
                   : tr.typeBadge == "AS-1" ? std::string_view("TORAIZ AS-1")
                   : tr.typeBadge == "PLUG" ? std::string_view("PLUGIN")
                                            : tr.typeBadge;
    cb.stretchBadge = tr.hasContent ? tr.stretchBadge : std::string_view{};
    cb.loopGlyph = tr.hasContent ? tr.loopGlyph : std::string_view{};
    cb.missing = tr.missing;
    cb.bypass = state_.bypassMode;
    // A body that shows a slot with presets puts its PRESET card in slot E (gui/core/Presets.h).
    auto* presets = presetOwner_ != nullptr ? presetOwner_->presetSource() : nullptr;
    cb.preset = presets != nullptr && presets->info(presetInfo_);
    if (cb.preset)
    {
        presetCaption_ = presetCaption(presetInfo_);
        presetName_ = presetInfo_.name.empty() ? std::string("No preset") : presetInfo_.name;
        cb.presetCaption = presetCaption_;
        cb.presetName = presetName_;
        cb.presetModified = presetInfo_.modified;
        cb.presetNone = presetInfo_.name.empty();
        cb.presetOrigin = presetInfo_.origin == PresetKind::User      ? std::string_view("USER")
                          : presetInfo_.origin == PresetKind::Factory ? std::string_view("FACTORY")
                                                                      : std::string_view{}; // INIT says it
        cb.presetChip = presetInfo_.chip;
        cb.back = true; // the card replaces the menu buttons: BACK leaves
    }
    if (nowMs - pressedAtMs_ > tk::motionFastMs)
        cb.pressed = -1; // pressed state for motion.fast (UID-156)
    contextBar_.set(cb);

    // Rail items: toggles and options show their bound parameter; a RailOwner body refines the state.
    const auto scope = state_.trackScope();
    for (std::size_t i = 0; i < rail_.size(); ++i)
    {
        auto& item = rail_[i];
        auto& st = item.state();
        if (isRailHole(*item.spec()))
            continue;
        st.focused = focus_.focused == static_cast<int>(i) && ! popupOpen();
        const auto key = item.spec()->binds;
        const auto* spec = key.empty() || values_ == nullptr ? nullptr : values_->spec(key);
        st.disabled = ! item.spec()->opens.empty() && nav_.resolve(item.spec()->opens) == nullptr &&
                      ! popupKnown(item.spec()->opens);
        if (spec != nullptr)
        {
            st.on = values_->get(key, scope) >= 0.5f;
            if (item.spec()->kind == RailItemSpec::Kind::Option)
                st.value = values_->label(key, scope, railText_[i].data(), static_cast<int>(railText_[i].size()));
        }
        if (railOwner_ != nullptr)
            railOwner_->railState(static_cast<int>(i), *item.spec(), st);
    }
    updateStripModel(nowMs);
}

void Shell::frame(DrawList& dl, double nowMs)
{
    nowMs_ = nowMs;
    eraseClosedPopups();
    if (nav_.changes() != seenChanges_)
        enterScreen(nowMs);
    if (! nav_.hasCurrent())
        return;
    std::uint16_t silencedMask = 0;
    for (std::size_t r = 0; r < base::kRacks; ++r)
        if (state_.racks[r].mute)
            silencedMask = static_cast<std::uint16_t>(silencedMask | (std::uint16_t{1} << r));
    feeds_.poll(nowMs, &state_, silencedMask);
    updateFrameModels(nowMs);

    const auto& base = theme::palette();
    auto ctx = context(base, nowMs);
    dl.fill(L::canvas, base.bg);

    // Body, with the screen push/pop transition: cross-fade + 16 lpx slide in the direction of travel (motion.slow).
    const double slowMs = state_.reduceMotion ? 0 : tk::motionSlowMs;
    const float t = theme::ease(theme::progress(nowMs, screenSinceMs_, slowMs));
    const auto bodyPalette = t < 1 ? theme::faded(base, t) : base;
    UiContext bodyCtx{bodyPalette, measure_, nowMs, focus_, themeStyle_};
    const bool modalScreen = nav_.current().modal;
    // For floating modal screens (PR-D2 D-12), draw static chrome behind the modal scrim/panel so L::modalPanel
    // (y=64..704 when KnobStrip collapses) is never occluded by ContextBar (y=32..112), matching Modal popups.
    if (modalScreen)
    {
        statusRow_.build(dl, ctx);
        contextBar_.build(dl, ctx);
        draw::scrim(dl, bodyPalette, L::canvas);
    }
    // During the transition the body is built into a scratch list and re-appended shifted by the slide offset (the
    // DrawList has no transform); otherwise it is built in place.
    const float slide =
        t < 1 && screenDirection_ != 0 ? L::screenSlide * (1 - t) * static_cast<float>(screenDirection_) : 0;
    auto& target = slide != 0 ? slideList_ : dl;
    if (slide != 0)
        slideList_.clear();
    if (modalScreen)
    {
        const RectF mr = activeModalRect();
        draw::panel(target, bodyPalette, themeStyle_, mr);
        draw::titleBand(target, bodyPalette, themeStyle_, mr, L::modalTitleH, nav_.current().title, false, true, true);
    }
    for (std::size_t i = 0; i < rail_.size(); ++i)
    {
        const auto& item = rail_[i];
        if (isRailHole(*item.spec()))
            continue;
        if (railOwner_ == nullptr ||
            ! railOwner_->railDraw(static_cast<int>(i), *item.spec(), item.state(), target, bodyCtx))
            item.build(target, bodyCtx);
    }
    if (meter_)
        meter_->build(target, bodyCtx);
    if (body_)
        body_->build(target, bodyCtx);
    if (slide != 0)
        for (const auto& c : slideList_.commands())
        {
            const bool clipped = c.clip.w > 0.0f && c.clip.h > 0.0f;
            if (clipped)
                dl.pushClip({c.clip.x + slide, c.clip.y, c.clip.w, c.clip.h});
            const RectF r{c.rect.x + slide, c.rect.y, c.rect.w, c.rect.h};
            if (c.op == DrawCmd::Op::Fill)
                dl.fill(r, c.argb, c.radius);
            else if (c.op == DrawCmd::Op::Stroke)
                dl.stroke(r, c.argb, c.strokeWidth, c.radius);
            else if (c.op == DrawCmd::Op::Image && c.image != nullptr)
                dl.image(r, *c.image, c.argb);
            else if (c.op == DrawCmd::Op::Text)
                dl.text(r.x, r.y, c.align, c.style, c.argb, slideList_.textOf(c));
            if (clipped)
                dl.popClip();
        }

    // The frame regions never animate (UID-015: static chrome).
    if (! modalScreen)
    {
        statusRow_.build(dl, ctx);
        contextBar_.build(dl, ctx);
    }
    const bool covered = std::any_of(stack_.begin(), stack_.end(), [](const auto& p) { return p->coversStrip(); });
    // A screen that bound its strip while it was built (PluginPage: the encoders' page) is shown this frame.
    if (stripRebound_)
        updateStripModel(nowMs);
    const bool collapsed = stripCollapsed();
    if (! covered && ! collapsed && ! popupStrip_)
        strip_.build(dl, ctx);
    buildPopups(dl, base, ctx, nowMs);
    // When a Modal popup owns the KnobStrip (D-13 1:1 binding), draw the strip above the scrim so it stays crisp.
    if (! covered && ! collapsed && popupStrip_)
        strip_.build(dl, ctx);
    // Global touch overlay (tooltip pill, crosshair, catch ghost) above popups & strip, below cautions & toasts.
    touch::buildTouchOverlay(dl, base, touchOverlay_, measure_);
    // Caution chips and the toast above the scrim & touch overlay (UID-916): at most two chips, then newest + "+n".
    float toastRightLimit = statusRow_.rightIndicatorsLeftX(measure_);
    if (cautionCount_ > 0)
    {
        float right = std::min(L::notifyX1, toastRightLimit - L::toastMinPad);
        if (cautionCount_ > 2)
        {
            moreText_.format("+%d", static_cast<int>(cautionCount_ - 1));
            right = Toast::drawCautionChip(dl, ctx, right, moreText_.view()) - tk::space[2];
            right = Toast::drawCautionChip(dl, ctx, right, cautions_[cautionCount_ - 1].text);
        }
        else
            for (std::size_t i = cautionCount_; i-- > 0;)
                right = Toast::drawCautionChip(dl, ctx, right, cautions_[i].text) - tk::space[2];
        toastRightLimit = std::min(toastRightLimit, right);
    }
    if (toast_)
    {
        toast_->tick(nowMs, measure_, statusRow_.breadcrumbEndX(measure_), toastRightLimit);
        if (! toast_->closed)
            toast_->build(dl, ctx);
    }
    changedSinceFrame_ = false;
}

void Shell::buildPopups(DrawList& dl, const tokens::Palette& base, UiContext& ctx, double nowMs)
{
    (void)ctx;
    // A scrim under each modal level (a nested popup dims its parent with a second scrim, UID-914).
    const double baseMs = state_.reduceMotion ? 0 : tk::motionBaseMs;
    int level = 0;
    for (const auto& p : stack_)
    {
        if (! p->modal() || ! p->visibleAt(nowMs))
            continue;
        const float e = theme::ease(theme::progress(nowMs, p->openedMs, baseMs));
        draw::scrim(dl, theme::faded(base, e), L::canvas);
        p->dx = level > 0 && p->kind() == PopupSpec::Kind::List ? L::nestedOffset : 0;
        p->dy = L::popupRise * (1 - e) + p->dx;
        const auto pal = e < 1 ? theme::faded(base, e) : base;
        UiContext pctx{pal, measure_, nowMs, focus_, themeStyle_};
        p->build(dl, pctx);
        ++level;
    }
    // Closing popups: the reverse of the open transition (fade + 8 lpx sink), scrim included.
    for (auto& p : closing_)
    {
        const float e = 1 - theme::ease(theme::progress(nowMs, p->closedMs, baseMs));
        if (e <= 0)
            continue;
        draw::scrim(dl, theme::faded(base, e), L::canvas);
        p->dy = L::popupRise * (1 - e) + p->dx;
        UiContext pctx{theme::faded(base, e), measure_, nowMs, focus_, themeStyle_};
        p->build(dl, pctx);
    }
    closing_.erase(
        std::remove_if(closing_.begin(), closing_.end(), [&](const auto& p) { return nowMs - p->closedMs >= baseMs; }),
        closing_.end());
}

bool Shell::dirty(double nowMs) const
{
    const bool idleSleepNow = idleSleepActive(state_);
    if (changedSinceFrame_ || nav_.changes() != seenChanges_ || nowMs - screenSinceMs_ < tk::motionSlowMs + 20 ||
        strip_.dirty(nowMs) || statusRow_.dirty(nowMs) || state_.padMuteView != drawnPadMuteView_ ||
        state_.cpu.view() != drawnCpu_.view() || state_.cpuHigh != drawnCpuHigh_ || idleSleepNow != drawnIdleSleep_)
        return true;
    const auto* hw = viewAs<viewmodel::HardwareSurfaceState>(viewmodel::kSurfaceStateView);
    if ((hw != nullptr) != drawnHasSurfaceState_)
        return true;
    if (hw != nullptr &&
        (hw->padMode != drawnSurfaceState_.padMode || hw->heldPadMode != drawnSurfaceState_.heldPadMode ||
         hw->modeHoldActive != drawnSurfaceState_.modeHoldActive || hw->stripMode != drawnSurfaceState_.stripMode ||
         hw->stripTouched != drawnSurfaceState_.stripTouched || hw->padsCaptured != drawnSurfaceState_.padsCaptured ||
         hw->globalRackPads != drawnSurfaceState_.globalRackPads ||
         hw->stripPosition != drawnSurfaceState_.stripPosition ||
         hw->modeHoldProgress != drawnSurfaceState_.modeHoldProgress))
        return true;
    const auto* fm = viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView);
    if (focusedModChanged(fm, drawnHasFocusedMod_, drawnFocusedMod_))
        return true;
    if (state_.cpu.view().empty() && dspLoad_ &&
        (dspShown() != dspShown_ || (dspShown_ && nowMs - dspSampledMs_ >= kDspIntervalMs)))
        return true; // the DSP readout turned on or off, or is due
    if ((body_ && body_->dirty(nowMs)) || (meter_ && meter_->dirty(nowMs)) || (toast_ && ! toast_->closed))
        return true;
    for (const auto& p : stack_)
        if (nowMs - p->openedMs < tk::motionBaseMs + timing::progressDelayMs + 20 || p->dirty(nowMs))
            return true;
    return ! closing_.empty();
}

void Shell::interruptAnimations() noexcept
{
    screenSinceMs_ = -1e9; // UID-065: input applies immediately and every running transition jumps to its end
    closing_.clear();      // a close fade ends at once
    for (auto& p : stack_)
        if (p->kind() != PopupSpec::Kind::Message || p->visibleAt(nowMs_))
            p->openedMs = std::min(p->openedMs, nowMs_ - tk::motionBaseMs);
}
} // namespace gui
