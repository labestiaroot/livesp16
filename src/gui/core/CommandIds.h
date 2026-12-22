#pragma once

// The UI command ids the screens, popups and shell emit (ScreenHost::command / UiCommand), as typed constants: one
// spelling per id instead of raw string literals scattered over the call sites (the app registers the same ids in
// UiRouter). Header-only and dependency-free, so gui/, params/ and app/ can all name them without breaking the module
// DAG (tools/lint/check-deps.py).
#include <string_view>

namespace gui::cmd
{
// Shell / navigation.
inline constexpr std::string_view kSceneFocus = "scene.focus";
inline constexpr std::string_view kMixerToggleLayer = "mixer.toggleLayer";
inline constexpr std::string_view kPatternCycleScope = "pattern.cycleScope";
inline constexpr std::string_view kDevicesOpen = "devices.open";

// Track / scene clipboard and deletion.
inline constexpr std::string_view kTrackCopyTo = "track.copyTo";
inline constexpr std::string_view kTrackCopyToScenes = "track.copyToScenes";
inline constexpr std::string_view kSceneCopyTo = "scene.copyTo";
inline constexpr std::string_view kTrackDelete = "track.delete";
inline constexpr std::string_view kSceneDelete = "scene.delete";

// Mixer / rack.
inline constexpr std::string_view kRackSetVolume = "rack.setVolume";
inline constexpr std::string_view kRackSetSendAPreFader = "rack.setSendAPreFader";
inline constexpr std::string_view kRackSetSendBPreFader = "rack.setSendBPreFader";
inline constexpr std::string_view kRackToggleSendAPreFader = "rack.toggleSendAPreFader";
inline constexpr std::string_view kRackToggleSendBPreFader = "rack.toggleSendBPreFader";

// Slices.
inline constexpr std::string_view kSliceAuto = "slice.auto";
inline constexpr std::string_view kSliceSetCount = "slice.setCount";

// LFO / motion.
inline constexpr std::string_view kLfoSetDestination = "lfo.setDestination";
inline constexpr std::string_view kLfoSetTarget = "lfo.setTarget";
inline constexpr std::string_view kLfoSetTargetDepth = "lfo.setTargetDepth";
inline constexpr std::string_view kLfoClearTarget = "lfo.clearTarget";
inline constexpr std::string_view kLfoToggleLearn = "lfo.toggleLearn";
inline constexpr std::string_view kMotionAddLane = "motion.addLane";
inline constexpr std::string_view kMotionSetLayer = "motion.setLayer";

// XY FX.
inline constexpr std::string_view kXyFxSetTargetRack = "xyfx.setTargetRack";

// Browse (the search text and the saved selection's name ride on the id's tail: these are the prefixes).
inline constexpr std::string_view kBrowseSetting = "browse.setting";
inline constexpr std::string_view kBrowseSearchPrefix = "browse.search.";

// Sampling / sample edit (the selection's name rides on the save prefix's tail).
inline constexpr std::string_view kSamplingDiscard = "sampling.discard";
inline constexpr std::string_view kSamplingKeep = "sampling.keep";
inline constexpr std::string_view kSamplingNormalize = "sampling.normalize";
inline constexpr std::string_view kSamplingFadeIn = "sampling.fadeIn";
inline constexpr std::string_view kSamplingFadeOut = "sampling.fadeOut";
inline constexpr std::string_view kSamplingSaveSelectionPrefix = "sampling.saveSelection.";
inline constexpr std::string_view kSampleTrim = "sample.trim";
inline constexpr std::string_view kSampleNormalize = "sample.normalize";
inline constexpr std::string_view kSampleFadeIn = "sample.fadeIn";
inline constexpr std::string_view kSampleFadeOut = "sample.fadeOut";
inline constexpr std::string_view kSampleReverse = "sample.reverse";
} // namespace gui::cmd
