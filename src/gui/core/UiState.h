// The shell's view state: what the frame shows and every screen reads (selected track UI-205/UID-502, transport
// indicators, context-bar readouts, SHIFT and step-hold state UID-161/166, master meter, the track summaries HOME
// draws). The shell owns it, fills it from the engine feeds once per frame, and hands a pointer to every body widget
// (WidgetArgs::state). Strings are fixed buffers or views of storage that outlives the frame: reading it never
// allocates.
#pragma once

#include "base/Limits.h"
#include "gui/core/UiSessionMemory.h"
#include "viewmodel/UiStateView.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace gui
{
static_assert(base::kScenes <= 99, "scene labels use %02d");
namespace detail
{
template <std::size_t N> constexpr std::array<float, N> filledFloatArray(float value) noexcept
{
    std::array<float, N> a{};
    for (std::size_t i = 0; i < N; ++i)
        a[i] = value;
    return a;
}
} // namespace detail

// Decoupled visual geometry style contract (D-18 / D-19, ADR-TWL-06): zero dynamic allocations, ready for external
// theme injection.
struct ThemeStyle
{
    float cornerRadius = 2.0f;      // rigid 0..2 lpx corners
    float outlineWidth = 1.5f;      // tactile 1.5..2 lpx default outlines
    float focusOutlineWidth = 2.0f; // active/selected rigid accent outline
    float tabAccentHeight = 2.0f;   // FolderTabs top accent bar height (2..3 lpx)
};
static_assert(std::is_trivially_copyable_v<ThemeStyle>);
using viewmodel::FixedText;
using TrackSummary = viewmodel::TrackSummary;
using RackSummary = viewmodel::RackSummary;

struct UiState
{
    int selectedTrack = 1; // 1–16, persists across screens (UID-502)
    int scene = 1, pattern = 1;
    bool playing = false, recArmed = false, dirty = false;
    bool shift = false;             // SHIFT held: fine steps + FINE captions (UID-161)
    int stepHeld = 0;               // 1–16 while a step key is held (UID-166), 0 = none
    std::uint16_t stepHeldMask = 0; // bit n-1: step key n (1–16) is held
    int shownBar = 0;  // 0–3: the bar the step keys show, toggle and lock on (the BAR keys, SEQUENCE's BAR)
    int stepEntry = 0; // SEQUENCE's TRIGGER TYPE, what a step key enters: 0 FULL, 1 HALF, 2 PARAM (SEQ-011)
    // BYPASS mode (UI-221): lit by the context bar's BYPASS; while on, a tap or push on a bypassable module toggles
    // its bypass instead of focusing or opening it. Ends with a second BYPASS tap or when the screen changes.
    bool bypassMode = false;
    FixedText<12> bpm{"120.0"}, quantize{"1/16"}, position{"001:01:01"};
    float bpmValue = 120.0f;
    FixedText<20> cpu{};
    bool cpuHigh = false;
    FixedText<96> notice{};
    bool pendingNoticeToast = false;
    bool dspBudgetWarned = false;
    std::string_view syncBadge{}; // empty = INTERNAL (hidden); "MIDI" / "LINK"
    bool syncLost = false;
    double midiInAtMs = -1e9, midiOutAtMs = -1e9;
    float masterDb[2] = {-120.0f, -120.0f}, masterPeakDb[2] = {-120.0f, -120.0f};
    double masterPeakAtMs[2] = {0, 0};
    float masterGain = 1.0f;
    std::array<TrackSummary, base::kTracks> tracks{};
    std::array<RackSummary, base::kRackBuses> racks{};
    std::array<float, base::kRacks> rackPeakHold = detail::filledFloatArray<base::kRacks>(-120.0f);
    std::uint16_t sceneTriggeredMask = 0;
    std::uint16_t activeRacksMask = 0;
    std::uint16_t playingRacksMask = 0;
    std::uint16_t sleepingRacksMask{0};
    std::uint8_t busSleepMask{0};
    int focusedScene = -1; // -1 = State 0 Global in SceneView; 0..15 = State 1 focused Scene 1..16
    int previewRack = -1;  // UI-only Global Selector cursor (0..15), zero audio commands; DD-P1-06: synced to
                           // ControlId::FocusedRack via RackCursorView; UiSync shows its tracks when focusedScene
                           // < 0 so turning the knob refreshes TRACKS immediately.
    int patternScope = 0;  // 0 = Global, 1 = Scene, 2 = Track
    int activeDeviceCount = 0;
    bool xyFxActive = false;
    int mixerLayer = 0;            // 0 = Layer 1 Racks 1..16 + Send/Master, 1 = Layer 2 Tracks 1..16
    int sceneLaunchQuantize = 4;   // 0..4: Off, Step, Beat, Bar, Pattern
    int deviceMatrixTab = 0;       // 0 = Tracks, 1 = Racks 1-16, 2 = Global Buses, 3 = Outputs (O1)
    int deviceMatrixRack = -1;     // -1 = follow activeScene(), 0..15 = pinned rack in device.matrix
    int deviceMatrixScroll = 0;    // preserved vertical scroll offset across fx.select round-trip
    int trackMenuReturnFocus = -1; // per-ScreenHost TrackMenu return focus (P1-10: zero process globals)
    int trackMenuReturnTrack = -1;
    int trackMenuReturnMode = -1;
    bool sequenceFollow = false; // PR-D2 D-14: OFF by default (shownBar stays fixed while editing)
    bool developerMode = false;  // PR-D2 D-16: OFF by default (fail-closed on hardware)
    int waveformStyle = 0;       // PR-B7B: 0 = TWO TONE (default), 1 = STANDARD
    bool scrollNames = true;     // PR-B7B: ON by default
    bool dark = true;            // UID-051 / D-19: TORAIZ PRO STUDIO dark-only canonical theme
    bool reduceMotion = false;   // UID-066
    // The SCENE | PATTERN context item is greyed (UI-206): set by the body each frame while switching is
    // blocked (SAMPLING/EDIT open, SMP-008; the song plays, ARR-007); the shell clears it on every screen entry.
    bool sceneLocked = false;
    // The sampler records / waits (SAMPLING/EDIT, LIVE SAMPLING: UID-777) — the status-row REC shows it too;
    // set by the body each frame (blinking in standby), cleared on every screen entry.
    bool samplerRec = false;
    // The pads' MUTE key, for the status row's MUTE / SOLO badge: Mute = MUTE pad mode (pads toggle mutes), Solo = the
    // MUTE key held (pads toggle solos). Set by the composition root every frame from the pad controller.
    enum class PadMuteView : std::uint8_t
    {
        None,
        Mute,
        Solo
    } padMuteView = PadMuteView::None;
    // Which THRU / sampling SOURCE the running devices deliver: the view "audio.inputs"
    // (gui/popups/InputSourcesView.h); a THRU track's `missing` is set by the app from it.

    UiSessionMemory sessionMemory{};
    bool armMuteMode = false;
    std::uint16_t armedRackMuteMask = 0;
    std::array<std::uint16_t, base::kRacks> armedTrackMuteMask{};

    double effectiveBpm() const noexcept
    {
        return (bpmValue > 0.0f && std::isfinite(bpmValue)) ? std::max(20.0, static_cast<double>(bpmValue)) : 120.0;
    }
    std::uint16_t effectiveStepHeldMask() const noexcept
    {
        if (stepHeldMask != 0)
            return stepHeldMask;
        if (stepHeld >= 1 && stepHeld <= base::kPads)
            return static_cast<std::uint16_t>(std::uint16_t{1} << (stepHeld - 1));
        return 0;
    }
    // The pattern step (1–64) the held step key locks: its step in the shown bar; 0 = none held.
    int heldPatternStep() const noexcept
    {
        const int s = stepHeld > 0 ? stepHeld : (stepHeldMask != 0 ? std::countr_zero(stepHeldMask) + 1 : 0);
        return s > 0 ? (shownBar & 3) * (base::kStepsPerPattern / 4) + s : 0;
    }
    const TrackSummary& selected() const noexcept
    {
        return tracks[static_cast<std::size_t>((selectedTrack - 1) & (base::kTracks - 1))];
    }
    // The 0-based scene index the UI is currently inspecting (focused SceneView slot, or the playing scene).
    // Aligned with UiSync's viewScene: an out-of-range focusedScene falls back to the playing scene.
    // PR-B contract: FrameArea (scene.focus / scene.selectGlobal) is the sole owner of focusedScene.
    // -1 = State 0 Global View (RACKS focus): pads address explicit Rack = pad, lamps paintScenePads(-1).
    // >= 0 = State 1 focused Rack N: pads address editScene tracks 1:1, lamps paint focused tracks/slices.
    // Screens and SurfaceHost must route through the scene.focus command so the engine's FocusedRack push
    // and the queued-launch guard (only queue when stopped) stay in one place; screens may additionally
    // mirror the same value optimistically for an immediate TRACKS refresh (idempotent with the owner).
    int activeScene() const noexcept
    {
        return (focusedScene >= 0 && focusedScene < base::kScenes ? focusedScene : (scene - 1)) & (base::kScenes - 1);
    }
    // engine::ParamChange scope of a track parameter of the selected track in the active scene.
    static constexpr std::uint16_t packTrackScope(int scene0, int track0) noexcept
    {
        return static_cast<std::uint16_t>(((scene0 & (base::kScenes - 1)) * base::kTracks) |
                                          (track0 & (base::kTracks - 1)));
    }
    std::uint16_t trackScope(int track1Based = 0) const noexcept
    {
        const int t = track1Based > 0 ? track1Based : selectedTrack;
        return packTrackScope(activeScene(), t - 1);
    }
};
} // namespace gui
