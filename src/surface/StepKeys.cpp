#include "surface/StepKeys.h"

#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <algorithm>
#include <array>
#include <bit>

namespace surface
{
namespace
{
model::PatternScope resolvePatternScope(const ShellPort& shell) noexcept
{
    if (shell.inSceneView())
        return shell.focusedScene() < 0 ? model::PatternScope::Global : model::PatternScope::Scene;
    if (shell.inTrackView())
        return model::PatternScope::Track;
    return static_cast<model::PatternScope>(std::clamp(shell.patternScope(), 0, 2));
}

void resolvePatternFocus(const ShellPort& shell, const domain::Performer& perf, model::PatternScope& scope, int& scene,
                         int& track) noexcept
{
    scope = resolvePatternScope(shell);
    scene = editScene(shell, perf.currentScene());
    track = shell.selectedTrack();
}
} // namespace

StepKeys::StepKeys(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell)
{
    lastChangeMs_.fill(-1e18);
}

int StepKeys::editPatternFor(int scene, int track) const noexcept
{
    if (resolvePatternScope(shell_) == model::PatternScope::Global && scene == perf_.currentScene())
        return perf_.currentPattern();
    return perf_.activePatternFor(scene, track);
}

void StepKeys::releaseHeldStep(int key) noexcept
{
    if (key < 1 || key > kKeys)
        return;
    const auto bit = static_cast<std::uint16_t>(std::uint16_t {1} << (key - 1));
    heldMask_ = static_cast<std::uint16_t>(heldMask_ & ~bit);
    addedMask_ = static_cast<std::uint16_t>(addedMask_ & ~bit);
    lockedMask_ = static_cast<std::uint16_t>(lockedMask_ & ~bit);
    if (heldMask_ == 0)
    {
        lastHeldStep_ = 0;
        heldScene_ = -1;
        heldTrack_ = -1;
        heldPattern_ = -1;
    }
    else if (lastHeldStep_ == key)
        lastHeldStep_ = std::countr_zero(heldMask_) + 1;
}

void StepKeys::clearHeld() noexcept
{
    heldMask_ = 0;
    addedMask_ = 0;
    lockedMask_ = 0;
    lastHeldStep_ = 0;
    heldScene_ = -1;
    heldTrack_ = -1;
    heldPattern_ = -1;
}

void StepKeys::sync() noexcept
{
    if (heldMask_ == 0)
        return;
    const int scene = editScene(shell_, perf_.currentScene());
    const int track = shell_.selectedTrack();
    const int pattern = editPatternFor(scene, track);
    if (scene != heldScene_ || track != heldTrack_ || pattern != heldPattern_)
        clearHeld();
}

int StepKeys::shownScene() const noexcept
{
    return editScene(shell_, perf_.currentScene());
}

int StepKeys::bars() const noexcept
{
    const int scene = editScene(shell_, perf_.currentScene());
    const int pattern = editPatternFor(scene, shell_.selectedTrack());
    const int length = perf_.patternLength(scene, pattern);
    return std::clamp((length + kKeys - 1) / kKeys, 1, kBars);
}

int StepKeys::shownBar() const
{
    return std::clamp(shell_.shownBar() + 1, 1, bars());
}

void StepKeys::select(int scene, int pattern)
{
    perf_.requestPattern(scene, pattern);
}

void StepKeys::selectScopedPattern(int pattern0)
{
    model::PatternScope scope = model::PatternScope::Global;
    int scene = 0, track = 0;
    resolvePatternFocus(shell_, perf_, scope, scene, track);
    perf_.requestScopedPattern(scope, scene, track, pattern0);
}

void StepKeys::patternKey(bool pressed, bool shift)
{
    if (! pressed)
    {
        if (patternDown_ && patternUsed_)
            mode_ = modeBeforePattern_; // PATTERN + pad was a clear gesture, not a mode change
        patternDown_ = false;
        return;
    }
    patternDown_ = true;
    patternUsed_ = false;
    modeBeforePattern_ = mode_;
    if (shift)
        mode_ = mode_ == KeyMode::Length ? KeyMode::Off : KeyMode::Length;
    else
        mode_ = mode_ == KeyMode::Pattern || mode_ == KeyMode::Length ? KeyMode::Off : KeyMode::Pattern;
    if (mode_ != KeyMode::Off)
        clearHeld();
}

bool StepKeys::stepKey(int key, bool pressed, bool sliceMode, int activeSlice, double nowMs)
{
    if (key < 1 || key > kKeys)
        return false;
    // 10 ms switch debounce on real clocks (PanelLink frames every 3 ms); frozen synthetic test clocks
    // (nowMs <= 0.0 or dt == 0.0) bypass it so zero-delay press/release pairs in unit tests still toggle.
    const auto idx = static_cast<std::size_t>(key - 1);
    const double dtMs = nowMs - lastChangeMs_[idx];
    if (nowMs > 0.0 && dtMs > 0.0 && dtMs < kDebounceMs)
        return mode_ != KeyMode::Off;
    if (nowMs >= 0.0)
        lastChangeMs_[idx] = nowMs;
    sync();
    const int scene = editScene(shell_, perf_.currentScene());
    const int track = shell_.selectedTrack();
    const int pattern = editPatternFor(scene, track);
    switch (mode_)
    {
    case KeyMode::Off:
    {
        // An empty step gets its trigger on the press, so it plays this pass; a set one is cleared on the release,
        // unless hold + turn locked it meanwhile.
        const int step = (shownBar() - 1) * kKeys + key - 1;
        const bool inside = step < perf_.patternLength(scene, pattern);
        const bool slice = sliceMode && activeSlice >= 0;
        const auto bit = static_cast<std::uint16_t>(std::uint16_t {1} << (key - 1));
        if (pressed)
        {
            heldScene_ = scene;
            heldTrack_ = track;
            heldPattern_ = pattern;
            heldMask_ = static_cast<std::uint16_t>(heldMask_ | bit);
            lastHeldStep_ = key;
            lockedMask_ = static_cast<std::uint16_t>(lockedMask_ & ~bit);
            const int entry = 1 + std::clamp(shell_.stepEntry(), 0, 2);
            bool added = false;
            if (inside)
            {
                if (slice)
                {
                    const int trig = perf_.stepTrig(scene, pattern, track, step);
                    const bool hasTrig = trig == 1 || trig == 2;
                    const int curSlice = perf_.stepSlice(scene, pattern, track, step);
                    added = (! hasTrig || curSlice != activeSlice) &&
                            perf_.toggleSliceStep(scene, pattern, track, step, activeSlice, entry);
                }
                else
                    added = perf_.setStepTrigger(scene, pattern, track, step, true, entry);
            }
            if (added)
                addedMask_ = static_cast<std::uint16_t>(addedMask_ | bit);
            else
                addedMask_ = static_cast<std::uint16_t>(addedMask_ & ~bit);
        }
        else if ((heldMask_ & bit) != 0)
        {
            if (heldScene_ == scene && heldTrack_ == track && heldPattern_ == pattern && inside &&
                (addedMask_ & bit) == 0 && (lockedMask_ & bit) == 0)
            {
                if (slice)
                    perf_.toggleSliceStep(scene, pattern, track, step, activeSlice);
                else
                    perf_.setStepTrigger(scene, pattern, track, step, false);
            }
            releaseHeldStep(key);
        }
        return false; // the shell sees the step keys too (hold + turn = a lock)
    }
    case KeyMode::Pattern:
        if (pressed)
            select(scene, key - 1);
        else
            releaseHeldStep(key);
        return true;
    case KeyMode::Length:
        if (pressed)
            perf_.setPatternLength(scene, pattern, (bars() - 1) * kKeys + key);
        else
            releaseHeldStep(key);
        return true;
    }
    return false;
}

bool StepKeys::barKey(int bar)
{
    if (bar < 1 || bar > kBars)
        return false;
    if (mode_ == KeyMode::Length)
    {
        const int scene = editScene(shell_, perf_.currentScene());
        perf_.setPatternLength(scene, editPatternFor(scene, shell_.selectedTrack()), bar * kKeys);
        return true;
    }
    if (mode_ == KeyMode::Off && ! sceneDown_ && ! patternDown_)
    {
        const int clamped = std::clamp(bar, 1, bars());
        shell_.showBar(clamped - 1);
        return true;
    }
    return false;
}

void StepKeys::lamps(LampFrame& f, int playStep, double beatPhase, bool playing, bool sliceMode,
                     int activeSlice) const noexcept
{
    const int curScene = perf_.currentScene(), curPattern = perf_.currentPattern();
    const int pendPattern = perf_.pendingPattern();
    const int pendScene = pendPattern >= 0 ? perf_.pendingScene() : -1;
    const int bar = shownBar(), playingBar = playing && playStep >= 0 ? playStep / kKeys + 1 : 0;
    // Every mode: the BAR keys show the pattern length and the position lamps the playing bar (UI-155).
    barLamps(bars(), bar, playingBar, playing, beatPhase, f);
    std::array<SlotState, kKeys> slots {};
    std::array<std::uint32_t, kKeys> rgb {};
    if (sceneDown_)
    {
        for (int s = 0; s < kKeys; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            rgb[i] = ledColour(perf_.sceneColour(s));
            slots[i] = s == curScene                ? SlotState::Current
                       : s == pendScene             ? SlotState::Pending
                       : perf_.sceneHasContent(s) ? SlotState::Recorded
                                                    : SlotState::Empty;
        }
        slotStepLamps(slots, rgb, f);
        return;
    }
    if (patternDown_ && mode_ != KeyMode::Length)
    {
        model::PatternScope scope = model::PatternScope::Global;
        int focusScene = curScene, focusTrack = shell_.selectedTrack();
        resolvePatternFocus(shell_, perf_, scope, focusScene, focusTrack);
        const int activePat = (scope == model::PatternScope::Global && focusScene == curScene)
                                  ? curPattern
                                  : perf_.activePatternFor(focusScene, focusTrack);
        const int scopedQueued = perf_.queuedPatternFor(focusScene, focusTrack);
        const int queuedPat = scope == model::PatternScope::Global && pendPattern >= 0 ? pendPattern : scopedQueued;
        const std::uint32_t col = scope == model::PatternScope::Track
                                      ? ledColour(perf_.track(focusScene, focusTrack).colour)
                                      : ledColour(perf_.sceneColour(focusScene));
        const auto content = perf_.patternContent(focusScene);
        for (int q = 0; q < kKeys; ++q)
        {
            const auto i = static_cast<std::size_t>(q);
            rgb[i] = col;
            slots[i] = q == queuedPat               ? SlotState::Pending
                       : q == activePat             ? SlotState::Current
                       : (content >> q & 1u) != 0   ? SlotState::Recorded
                                                    : SlotState::Empty;
        }
        slotStepLamps(slots, rgb, f);
        return;
    }
    switch (mode_)
    {
    case KeyMode::Length: lengthModeLamps(bars(), f); return;
    case KeyMode::Pattern:
    {
        const int shown = shownScene();
        const int shownCurrent = editPatternFor(shown, shell_.selectedTrack());
        const auto content = perf_.patternContent(shown);
        for (int q = 0; q < kKeys; ++q)
        {
            const auto i = static_cast<std::size_t>(q);
            rgb[i] = ledColour(perf_.sceneColour(shown));
            slots[i] = q == shownCurrent                          ? SlotState::Current
                       : shown == pendScene && q == pendPattern ? SlotState::Pending
                       : (content >> q & 1u) != 0               ? SlotState::Recorded
                                                                : SlotState::Empty;
        }
        slotStepLamps(slots, rgb, f);
        return;
    }
    case KeyMode::Off: break;
    }
    // Step entry: the shown bar of the selected track (UI-153), its locked steps, the playing step white.
    const int track = shell_.selectedTrack();
    const int editSc = editScene(shell_, curScene);
    const int editPat = editPatternFor(editSc, track);
    const int length = perf_.patternLength(editSc, editPat);
    const int first = (bar - 1) * kKeys;
    const std::uint32_t trackRgb = ledColour(perf_.track(editSc, track).colour);
    std::array<std::uint8_t, kKeys> trig {};
    std::array<std::uint32_t, kKeys> stepRgb {};
    std::uint16_t blinkMask = 0;
    for (int k = 0; k < kKeys; ++k)
    {
        const int step = first + k;
        const auto idx = static_cast<std::size_t>(k);
        if (step < length)
        {
            trig[idx] = static_cast<std::uint8_t>(perf_.stepTrig(editSc, editPat, track, step));
            const int sl = perf_.stepSlice(editSc, editPat, track, step);
            stepRgb[idx] = sl >= 0 ? ledColour(perf_.sliceColour(editSc, track, sl)) : trackRgb;
            if (sliceMode && activeSlice >= 0 && trig[idx] != 0 && sl == activeSlice)
                blinkMask = static_cast<std::uint16_t>(blinkMask | (1u << k));
        }
        else
            stepRgb[idx] = trackRgb;
    }
    const std::uint16_t locked =
        sliceMode || first >= length
            ? std::uint16_t {0}
            : static_cast<std::uint16_t>(perf_.lockedSteps(editSc, editPat, track) >> first &
                                         ((std::uint64_t {1} << std::min(kKeys, length - first)) - 1));
    const int play = playingBar == bar ? playStep % kKeys + 1 : 0;
    sequenceStepLamps(trig, locked, stepRgb, blinkMask, play, f);
}
} // namespace surface
