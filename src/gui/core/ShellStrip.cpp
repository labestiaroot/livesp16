#include "gui/core/ShellInternal.h"

#include "gui/core/Timing.h"
#include "params/Params.h"
#include "viewmodel/FeedsView.h"

#include <algorithm>
#include <bit>

namespace gui
{
namespace
{
bool isInsertFxLockKey(std::string_view key) noexcept
{
    return key.starts_with("fx1.") || key.starts_with("fx2.") || key.starts_with("trk2.") || key.starts_with("trk3.") ||
           key.starts_with("trk4.") || key.starts_with("trk5.");
}

bool mapTrackModSlot(params::ParamId id, viewmodel::ModTickSlot& out) noexcept
{
    using Id = params::ParamId;
    using Slot = viewmodel::ModTickSlot;
    switch (id)
    {
    case Id::TrackVolume:
        out = Slot::Level;
        return true;
    case Id::TrackPan:
        out = Slot::Pan;
        return true;
    case Id::SendAmount:
        out = Slot::SendA;
        return true;
    case Id::SendAmountB:
        out = Slot::SendB;
        return true;
    case Id::PlaybackPitch:
        out = Slot::Pitch;
        return true;
    case Id::EnvAttack:
        out = Slot::AmpAttack;
        return true;
    case Id::EnvHold:
        out = Slot::AmpHold;
        return true;
    case Id::EnvDecay:
        out = Slot::AmpDecay;
        return true;
    case Id::EnvSustain:
        out = Slot::AmpSustain;
        return true;
    case Id::EnvRelease:
        out = Slot::AmpRelease;
        return true;
    case Id::EnvVelocity:
        out = Slot::AmpVelocity;
        return true;
    case Id::PlaybackStart:
        out = Slot::SampleStart;
        return true;
    case Id::PlaybackLength:
        out = Slot::SampleEnd;
        return true;
    case Id::SliceNumber:
        out = Slot::Slice;
        return true;
    case Id::SeqStepProb:
        out = Slot::StepProb;
        return true;
    case Id::SeqStepMute:
        out = Slot::StepMute;
        return true;
    default:
        return false;
    }
}

bool mapRackModSlot(const params::ParamSpec* ps, std::string_view key, viewmodel::RackModTickSlot& out) noexcept
{
    using Id = params::ParamId;
    using Slot = viewmodel::RackModTickSlot;
    if (key == "rack.sendA")
    {
        out = Slot::SendA;
        return true;
    }
    if (ps == nullptr)
        return false;
    switch (ps->id)
    {
    case Id::RackVolume:
        out = Slot::Volume;
        return true;
    case Id::RackPan:
        out = Slot::Pan;
        return true;
    case Id::RackSendA:
        out = Slot::SendA;
        return true;
    case Id::RackSendB:
        out = Slot::SendB;
        return true;
    default:
        return false;
    }
}

bool parseFxKnobSuffix(std::string_view key, std::string_view prefix, int& knobIdx) noexcept
{
    if (key.size() != prefix.size() + 2 || ! key.starts_with(prefix) || key[prefix.size()] != 'p')
        return false;
    const char d = key[prefix.size() + 1];
    if (d < '1' || d > static_cast<char>('0' + base::kKnobs))
        return false;
    knobIdx = d - '1';
    return true;
}

bool mapStaticFxKnob(std::string_view key, int scopeRack, int scopeTrack, int& logicalSlot, int& knobIdx) noexcept
{
    const int trackBase = scopeTrack * base::kTrackChainMax;
    if (parseFxKnobSuffix(key, "fx1.", knobIdx))
    {
        logicalSlot = trackBase + 0;
        return true;
    }
    if (parseFxKnobSuffix(key, "fx2.", knobIdx))
    {
        logicalSlot = trackBase + 1;
        return true;
    }
    if (parseFxKnobSuffix(key, "fx3.", knobIdx))
    {
        logicalSlot = trackBase + 2;
        return true;
    }
    const int rackBase = base::kTracks * base::kTrackChainMax + scopeRack * base::kRackChainMax;
    if (parseFxKnobSuffix(key, "rack.fx1.", knobIdx))
    {
        logicalSlot = rackBase + 0;
        return true;
    }
    if (parseFxKnobSuffix(key, "rack.fx2.", knobIdx))
    {
        logicalSlot = rackBase + 1;
        return true;
    }
    if (parseFxKnobSuffix(key, "rack.fx3.", knobIdx))
    {
        logicalSlot = rackBase + 2;
        return true;
    }
    constexpr int kSendABase = base::kTracks * base::kTrackChainMax + base::kRackBuses * base::kRackChainMax;
    if (parseFxKnobSuffix(key, "sendA.fx1.", knobIdx))
    {
        logicalSlot = kSendABase + 0;
        return true;
    }
    if (parseFxKnobSuffix(key, "sendA.fx2.", knobIdx))
    {
        logicalSlot = kSendABase + 1;
        return true;
    }
    constexpr int kSendBBase = kSendABase + base::kSendChainMax;
    if (parseFxKnobSuffix(key, "sendB.fx1.", knobIdx))
    {
        logicalSlot = kSendBBase + 0;
        return true;
    }
    if (parseFxKnobSuffix(key, "sendB.fx2.", knobIdx))
    {
        logicalSlot = kSendBBase + 1;
        return true;
    }
    return false;
}
} // namespace

// --- strip binding ---------------------------------------------------------------------------------------------------
void Shell::resolveStrip()
{
    if (! nav_.hasCurrent())
        return;
    const PopupWidget* top = nullptr;
    for (auto it = stack_.rbegin(); it != stack_.rend() && top == nullptr; ++it)
        if (! (*it)->closed && ! (*it)->bindings().empty())
            top = it->get();
    popupStrip_ = top != nullptr;
    const void* source = top != nullptr              ? static_cast<const void*>(top)
                         : stripOverride_ != nullptr ? static_cast<const void*>(stripOverride_)
                                                     : static_cast<const void*>(&nav_.current());
    if (source == boundSource_)
        return;
    boundSource_ = source;
    stripRebound_ = true;
    const auto prevKeys = boundKey_;
    bound_.fill(nullptr);
    boundKey_.fill({});
    if (top != nullptr) // the popup's own columns (UID-125, PR-D2 D-13): show modal's real title in owner bar
    {
        for (const auto& b : top->bindings())
            if (b.column < base::kKnobs && values_ != nullptr)
            {
                boundKey_[b.column] = b.key;
                bound_[b.column] = values_->spec(b.key);
            }
        for (std::size_t n = 0; n < bound_.size(); ++n)
            if (bound_[n] == nullptr || boundKey_[n] != prevKeys[n])
                touchedMs_[n] = -1e9;
        groupMask_ = 0;
        const auto title = top->stripTitle();
        tab_.set(title.empty() ? nav_.current().title : title);
        return;
    }
    const auto& strip = stripOverride_ != nullptr ? *stripOverride_ : nav_.current().strip;
    for (std::size_t n = 0; n < bound_.size(); ++n)
    {
        boundKey_[n] = strip.columns[n];
        const auto* own =
            stripOwner_ != nullptr && ! strip.columns[n].empty() ? stripOwner_->stripSpec(strip.columns[n]) : nullptr;
        bound_[n] = own != nullptr                                   ? own
                    : strip.columns[n].empty() || values_ == nullptr ? nullptr
                                                                     : values_->spec(strip.columns[n]);
        if (bound_[n] == nullptr || boundKey_[n] != prevKeys[n])
            touchedMs_[n] = -1e9;
    }
    groupMask_ = strip.groupMask;
    tab_.set(strip.tab.empty() && nav_.current().modal ? nav_.current().title : strip.tab);
}

std::uint16_t Shell::activeStripScope() const noexcept
{
    if (! popupStrip_ && stripOwner_ != nullptr)
        if (const auto s = stripOwner_->stripScope(); s.has_value())
            return *s;
    return state_.trackScope();
}

bool Shell::knobLockable(int n0) const
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return false;
    const auto n = static_cast<std::size_t>(n0);
    const ColumnSpec* spec = bound_[n];
    std::string_view key = boundKey_[n];
    const bool pendingNav = nav_.hasCurrent() && nav_.changes() != seenChanges_;
    if (pendingNav)
    {
        const auto& strip = nav_.current().strip;
        key = strip.columns[n];
        spec = key.empty() ? nullptr : values_->spec(key);
    }
    if (spec == nullptr || ! spec->lockable)
        return false;
    if (values_->columnDisabled(key, pendingNav ? state_.trackScope() : activeStripScope()))
        return false;
    if (! pendingNav && ! stripRebound_)
    {
        const auto& col = strip_.model().columns[n];
        if (col.readOnly || (col.disabled && state_.effectiveStepHeldMask() == 0))
            return false;
    }
    return true;
}

void Shell::turnEncoder(int n0, int detents, double nowMs)
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return;
    if (nav_.changes() != seenChanges_) // the screen changed since the strip was bound: rebind first
        resolveStrip();
    const auto n = static_cast<std::size_t>(n0);
    const auto* spec = bound_[n];
    const auto key = boundKey_[n];
    const auto& col = strip_.model().columns[n];
    if (spec == nullptr || col.disabled || col.readOnly || detents == 0)
        return; // an empty or disabled column ignores its encoder (UI-002/003)
    const auto scope = activeStripScope();
    if (stripOwner_ != nullptr && ! popupStrip_ && stripOwner_->stripTurn(n0, *spec, detents, state_.shift))
    {
        touchedMs_[n] = nowMs;
        strip_.lastTouchMs = nowMs;
        changedSinceFrame_ = true;
        log("INPUT knob%d %+d (%.*s, screen)", n0 + 1, detents, static_cast<int>(key.size()), key.data());
        return;
    }
    const std::uint16_t heldMask = state_.effectiveStepHeldMask();
    float v = values_->get(key, scope);
    if (heldMask != 0)
    {
        if (! spec->lockable)
            return; // greyed while a step is held (UI-204)
        const int heldCount = std::popcount(heldMask);
        const int barOffset = (state_.shownBar & 3) * (base::kStepsPerPattern / 4);
        if (heldCount > 1)
        {
            const std::uint64_t patMask = static_cast<std::uint64_t>(heldMask) << barOffset;
            float cur = v;
            values_->lockOf(key, scope, state_.heldPatternStep(), cur);
            const float next = spec->step(cur, detents, state_.shift);
            if (! values_->setLockMulti(key, scope, patMask, next))
            {
                for (int k = 0; k < base::kPads; ++k)
                {
                    if ((heldMask >> k & 1u) == 0)
                        continue;
                    values_->setLock(key, scope, barOffset + k + 1, next);
                }
            }
        }
        else
        {
            const int patternStep = barOffset + std::countr_zero(heldMask) + 1;
            float cur = v;
            values_->lockOf(key, scope, patternStep, cur);
            values_->setLock(key, scope, patternStep, spec->step(cur, detents, state_.shift));
        }
    }
    else
        values_->set(key, scope, spec->step(v, detents, state_.shift));
    touchedMs_[n] = nowMs;
    strip_.lastTouchMs = nowMs;
    changedSinceFrame_ = true;
    float now = values_->get(key, scope);
    if (heldMask != 0)
        values_->lockOf(key, scope, state_.heldPatternStep(), now);
    char buf[32];
    const int len = std::clamp(spec->formatValue(now, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1);
    log("INPUT knob%d %+d (%.*s = %.*s%s)", n0 + 1, detents, static_cast<int>(key.size()), key.data(), len, buf,
        heldMask != 0 ? " lock" : "");
}

bool Shell::resetEncoder(int n0, double nowMs)
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return false;
    if (nav_.changes() != seenChanges_)
        resolveStrip();
    const auto n = static_cast<std::size_t>(n0);
    const auto* spec = bound_[n];
    const auto key = boundKey_[n];
    const auto& col = strip_.model().columns[n];
    if (spec == nullptr || col.disabled || col.readOnly || key.empty())
        return false;
    if (values_->spec(key) == nullptr)
        return false;
    float target = 0.0f;
    if (spec->hasDefault)
        target = spec->clamp(spec->defaultValue);
    else if (spec->bipolar && spec->minValue <= 0.0f && spec->maxValue >= 0.0f)
        target = 0.0f;
    else
        return false;

    const auto scope = activeStripScope();
    const std::uint16_t heldMask = state_.effectiveStepHeldMask();
    if (heldMask != 0)
    {
        if (! spec->lockable)
            return false;
        const int barOffset = (state_.shownBar & 3) * (base::kStepsPerPattern / 4);
        if (std::popcount(heldMask) > 1)
        {
            const std::uint64_t patMask = static_cast<std::uint64_t>(heldMask) << barOffset;
            if (! values_->setLockMulti(key, scope, patMask, target))
            {
                for (int k = 0; k < base::kPads; ++k)
                {
                    if ((heldMask >> k & 1u) == 0)
                        continue;
                    values_->setLock(key, scope, barOffset + k + 1, target);
                }
            }
        }
        else
            values_->setLock(key, scope, barOffset + std::countr_zero(heldMask) + 1, target);
    }
    else
        values_->set(key, scope, target);

    touchedMs_[n] = nowMs;
    strip_.lastTouchMs = nowMs;
    changedSinceFrame_ = true;
    float now = target;
    if (heldMask != 0)
        values_->lockOf(key, scope, state_.heldPatternStep(), now);
    else
        now = values_->get(key, scope);
    char buf[32]{};
    const int len = std::clamp(spec->formatValue(now, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1);
    log("INPUT knob%d shift+push reset (%.*s = %.*s%s)", n0 + 1, static_cast<int>(key.size()), key.data(), len, buf,
        heldMask != 0 ? " lock" : "");
    FixedText<48> toastMsg{};
    toastMsg.format("%.*s reset (%.*s)", static_cast<int>(spec->label.size()), spec->label.data(), len, buf);
    showToast(toastMsg.view());
    return true;
}

bool Shell::cycleColumnLockMode(int n0, double nowMs)
{
    if (n0 < 0 || n0 >= base::kKnobs || values_ == nullptr)
        return false;
    const std::uint16_t heldMask = state_.effectiveStepHeldMask();
    if (heldMask == 0)
        return false;
    if (nav_.changes() != seenChanges_)
        resolveStrip();
    const auto n = static_cast<std::size_t>(n0);
    const auto* spec = bound_[n];
    const auto key = boundKey_[n];
    const auto& col = strip_.model().columns[n];
    if (spec == nullptr || ! spec->lockable || col.disabled || col.readOnly || key.empty())
        return false;
    const int barOffset = (state_.shownBar & 3) * (base::kStepsPerPattern / 4);
    const std::uint64_t patMask = static_cast<std::uint64_t>(heldMask) << barOffset;
    const bool allowRing = isInsertFxLockKey(key);
    std::uint8_t newMode = 0;
    if (! values_->cycleLockMode(key, activeStripScope(), patMask, allowRing, &newMode))
        return false;
    touchedMs_[n] = nowMs;
    strip_.lastTouchMs = nowMs;
    changedSinceFrame_ = true;
    updateStripModel(nowMs);
    const std::string_view label =
        newMode == 1 ? std::string_view("LATCH") : (newMode == 3 ? std::string_view("RING") : std::string_view("STEP"));
    log("INPUT knob%d tap lock mode (%.*s -> %.*s)", n0 + 1, static_cast<int>(key.size()), key.data(),
        static_cast<int>(label.size()), label.data());
    showToast(newMode == 1 ? "Lock mode: LATCH" : (newMode == 3 ? "Lock mode: RING" : "Lock mode: STEP"));
    return true;
}

void Shell::updateStripModel(double nowMs)
{
    resolveStrip();
    stripRebound_ = false;
    auto& m = strip_.model();
    const std::uint16_t heldMask = state_.effectiveStepHeldMask();
    m.stepHeld = state_.stepHeld > 0 ? state_.stepHeld : (heldMask != 0 ? std::countr_zero(heldMask) + 1 : 0);
    m.stepHeldCount = std::popcount(heldMask);
    m.groupMask = groupMask_;
    // "{track}" in a tab is the selected track's number (HOME: "TRACK {track}" → "TRACK 1").
    const auto t = tab_.view();
    if (const auto at = t.find("{track}"); at != std::string_view::npos)
    {
        tabShown_.format("%.*s%d%.*s", static_cast<int>(at), t.data(), state_.selectedTrack,
                         static_cast<int>(t.size() - at - 7), t.data() + at + 7);
        m.tab = tabShown_.view();
    }
    else
        m.tab = t;
    const auto scope = activeStripScope();
    const auto* mod = viewAs<viewmodel::FocusedModSnapshot>(viewmodel::kFocusedModView);
    drawnHasFocusedMod_ = (mod != nullptr);
    if (mod != nullptr)
        drawnFocusedMod_ = *mod;
    else
        drawnFocusedMod_ = {};
    const int scopeRack = static_cast<int>((scope / base::kTracks) & (base::kScenes - 1));
    const int scopeTrack = static_cast<int>(scope % base::kTracks);
    for (std::size_t n = 0; n < m.columns.size(); ++n)
    {
        auto& c = m.columns[n];
        c = {};
        const auto* spec = bound_[n];
        if (spec == nullptr)
            continue;
        const auto key = boundKey_[n];
        c.spec = spec;
        c.scrollNames = state_.scrollNames;
        c.reduceMotion = state_.reduceMotion;
        if (values_ != nullptr)
        {
            c.value = values_->get(key, scope);
            if (heldMask != 0)
            {
                float lock = 0;
                if (values_->lockOf(key, scope, state_.heldPatternStep(), lock))
                {
                    c.locked = true;
                    c.value = lock;
                    const std::uint8_t mode = values_->lockModeOf(key, scope, state_.heldPatternStep());
                    if (mode == 1)
                        c.subReadout = "LATCH";
                    else if (mode == 3)
                        c.subReadout = "RING";
                }
                c.disabled = ! spec->lockable;
            }
            if (values_->columnDisabled(key, scope))
                c.disabled = true;
        }
        else if (heldMask != 0)
            c.disabled = ! spec->lockable;
        c.touched = nowMs - touchedMs_[n] < timing::recentlyTouchedMs;
        c.fine = state_.shift;
        if (mod != nullptr && mod->valid != 0 && ! key.empty())
        {
            const auto* ps = params::find(key);
            if (ps != nullptr && static_cast<int>(mod->rack) == scopeRack && static_cast<int>(mod->track) == scopeTrack)
            {
                viewmodel::ModTickSlot slot{};
                if (mapTrackModSlot(ps->id, slot) && mod->trackActive(slot))
                {
                    c.hasModTick = true;
                    c.modValue01 = mod->trackValue(slot);
                }
            }
            if (! c.hasModTick && static_cast<int>(mod->rack) == scopeRack)
            {
                viewmodel::RackModTickSlot rSlot{};
                if (mapRackModSlot(ps, key, rSlot) && mod->rackActive(rSlot))
                {
                    c.hasModTick = true;
                    c.modValue01 = mod->rackValue(rSlot);
                }
            }
            if (! c.hasModTick && mod->fxSlot != 0xFFFFu)
            {
                int logicalSlot = -1;
                int knobIdx = -1;
                if (mapStaticFxKnob(key, scopeRack, scopeTrack, logicalSlot, knobIdx) &&
                    logicalSlot == static_cast<int>(mod->fxSlot) && mod->fxKnobActive(knobIdx))
                {
                    c.hasModTick = true;
                    c.modValue01 = mod->fxKnobValue(knobIdx);
                }
            }
        }
        if (stripOwner_ != nullptr && ! popupStrip_)
            stripOwner_->stripColumn(static_cast<int>(n), c);
    }
}

void Shell::dragColumn(int column0)
{
    if (column0 < 0 || column0 >= base::kKnobs || touchOwner_ != TouchOwner::Body)
        return;
    dragColumn_ = column0; // the rest of this touch turns the column (UID-163)
    dragY_ = touchY_;
}

// The status row's MUTE badge detail: the current scene's tracks' MUTE MODE — one name when they agree, else the split.
// Cached by the values' revision (Core 0: no 16-get param storm every frame); revision 0 = no tracking, recompute.
std::string_view Shell::muteModeSummary()
{
    if (state_.padMuteView != UiState::PadMuteView::Mute || values_ == nullptr ||
        values_->spec("track.muteMode") == nullptr)
    {
        muteModeValid_ = false;
        return {};
    }
    const std::uint64_t rev = values_->revision();
    const std::uint16_t scope = state_.trackScope();
    if (rev != 0 && muteModeValid_ && rev == muteModeRev_ && scope == muteModeScope_ &&
        state_.padMuteView == muteModeView_)
    {
        if (muteModeSteps_ == 0)
            return "STOP SOUND";
        if (muteModeSteps_ == base::kTracks)
            return "STOP STEPS";
        return muteModeText_.view();
    }
    int steps = 0;
    for (int t = 1; t <= base::kTracks; ++t)
        steps += values_->get("track.muteMode", state_.trackScope(t)) >= 0.5f ? 1 : 0;
    if (rev != 0)
    {
        muteModeRev_ = rev;
        muteModeScope_ = scope;
        muteModeView_ = state_.padMuteView;
        muteModeSteps_ = steps;
        muteModeValid_ = true;
    }
    if (steps == 0)
        return "STOP SOUND";
    if (steps == base::kTracks)
        return "STOP STEPS";
    muteModeText_.format("SOUND %d \xC2\xB7 STEPS %d", base::kTracks - steps, steps); // ·
    return muteModeText_.view();
}

bool Shell::dspShown() const
{
    return values_ != nullptr && values_->spec("ui.showDsp") != nullptr && values_->get("ui.showDsp", 0) >= 0.5f;
}
} // namespace gui
