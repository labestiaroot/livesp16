#include "surface/StepKeys.h"

#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <algorithm>
#include <array>

namespace surface
{
StepKeys::StepKeys(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell) {}

int StepKeys::shownScene() const noexcept
{
    return mode_ == KeyMode::ScenePatterns ? chosenScene_ : perf_.currentScene();
}

int StepKeys::bars() const noexcept
{
    const int length = perf_.patternLength(perf_.currentScene(), perf_.currentPattern());
    return std::clamp((length + kKeys - 1) / kKeys, 1, kBars);
}

void StepKeys::select(int scene, int pattern)
{
    perf_.requestPattern(scene, pattern);
}

void StepKeys::sceneKey(bool pressed)
{
    if (pressed)
        mode_ = mode_ == KeyMode::Scene || mode_ == KeyMode::ScenePatterns ? KeyMode::Off : KeyMode::Scene;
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
}

bool StepKeys::stepKey(int key, bool pressed, bool sliceMode, int activeSlice)
{
    if (key < 1 || key > kKeys)
        return false;
    const int scene = perf_.currentScene(), pattern = perf_.currentPattern();
    switch (mode_)
    {
    case KeyMode::Off:
        if (pressed)
        {
            heldStep_ = key;
            lockWritten_ = false;
        }
        else if (heldStep_ == key)
        {
            const int step = (shownBar_ - 1) * kKeys + key - 1;
            if (! lockWritten_ && step < perf_.patternLength(scene, pattern))
            {
                if (sliceMode && activeSlice >= 0)
                    perf_.toggleSliceStep(scene, pattern, shell_.selectedTrack(), step, activeSlice);
                else
                    perf_.toggleStep(scene, pattern, shell_.selectedTrack(), step);
            }
            heldStep_ = 0;
        }
        return false; // the shell sees the step keys too (hold + turn = a lock)
    case KeyMode::Pattern:
        if (pressed)
            select(scene, key - 1);
        return true;
    case KeyMode::Scene:
        if (pressed)
        {
            chosenScene_ = key - 1; // stage 2: the keys show that scene's patterns
            mode_ = KeyMode::ScenePatterns;
        }
        return true;
    case KeyMode::ScenePatterns:
        if (pressed)
            select(chosenScene_, key - 1);
        return true;
    case KeyMode::Length:
        if (pressed)
            perf_.setPatternLength(scene, pattern, (bars() - 1) * kKeys + key);
        return true;
    }
    return false;
}

bool StepKeys::barKey(int bar)
{
    if (bar < 1 || bar > kBars)
        return false;
    if (mode_ == KeyMode::Length)
        perf_.setPatternLength(perf_.currentScene(), perf_.currentPattern(), bar * kKeys);
    else if (mode_ == KeyMode::Off)
        shownBar_ = std::min(bar, bars());
    return true;
}

void StepKeys::lamps(LampFrame& f, int playStep, double beatPhase, bool playing, bool sliceMode,
                     int activeSlice) const noexcept
{
    const int curScene = perf_.currentScene(), curPattern = perf_.currentPattern();
    const int pendPattern = perf_.pendingPattern();
    const int pendScene = pendPattern >= 0 ? perf_.pendingScene() : -1;
    std::array<SlotState, kKeys> slots {};
    std::array<std::uint32_t, kKeys> rgb {};
    switch (mode_)
    {
    case KeyMode::Length: lengthModeLamps(bars(), f); return;
    case KeyMode::Scene:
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
    case KeyMode::Pattern:
    case KeyMode::ScenePatterns:
    {
        const int shown = shownScene();
        const auto content = perf_.patternContent(shown);
        for (int q = 0; q < kKeys; ++q)
        {
            const auto i = static_cast<std::size_t>(q);
            rgb[i] = ledColour(perf_.sceneColour(shown));
            slots[i] = shown == curScene && q == curPattern   ? SlotState::Current
                       : shown == pendScene && q == pendPattern ? SlotState::Pending
                       : (content >> q & 1u) != 0               ? SlotState::Recorded
                                                                : SlotState::Empty;
        }
        slotStepLamps(slots, rgb, f);
        return;
    }
    case KeyMode::Off: break;
    }
    // Step entry: the shown bar of the selected track (UI-153), the playing step white.
    const int track = shell_.selectedTrack();
    const int length = perf_.patternLength(curScene, curPattern);
    const std::uint32_t trackRgb = ledColour(perf_.track(curScene, track).colour);
    std::array<std::uint8_t, kKeys> trig {};
    std::array<std::uint32_t, kKeys> stepRgb {};
    std::uint16_t blinkMask = 0;
    for (int k = 0; k < kKeys; ++k)
    {
        const int step = (shownBar_ - 1) * kKeys + k;
        const auto idx = static_cast<std::size_t>(k);
        if (step < length)
        {
            trig[idx] = static_cast<std::uint8_t>(perf_.stepTrig(curScene, curPattern, track, step));
            const int sl = perf_.stepSlice(curScene, curPattern, track, step);
            stepRgb[idx] = sl >= 0 ? ledColour(perf_.sliceColour(curScene, track, sl)) : trackRgb;
            if (sliceMode && activeSlice >= 0 && trig[idx] != 0 && sl == activeSlice)
                blinkMask = static_cast<std::uint16_t>(blinkMask | (1u << k));
        }
        else
            stepRgb[idx] = trackRgb;
    }
    const int bar0 = shownBar_ - 1;
    const int play = playing && playStep >= 0 && playStep / kKeys == bar0 ? playStep % kKeys + 1 : 0;
    sequenceStepLamps(trig, stepRgb, blinkMask, play, f);
    barLamps(bars(), shownBar_, playing && playStep >= 0 ? playStep / kKeys + 1 : 0, playing, beatPhase, f);
}
} // namespace surface
