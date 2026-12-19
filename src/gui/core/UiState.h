// The shell's view state: what the frame shows and every screen reads (selected track UI-205/UID-502, transport
// indicators, context-bar readouts, SHIFT and step-hold state UID-161/166, master meter, the track summaries HOME
// draws). The shell owns it, fills it from the engine feeds once per frame, and hands a pointer to every body widget
// (WidgetArgs::state). Strings are fixed buffers or views of storage that outlives the frame: reading it never
// allocates.
#pragma once

#include "base/Compiler.h"
#include "base/Limits.h"

#include <array>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <type_traits>

namespace gui
{
static_assert(base::kScenes <= 99, "scene labels use %02d");
namespace detail
{
template <std::size_t N>
constexpr std::array<float, N> filledFloatArray(float value) noexcept
{
    std::array<float, N> a {};
    for (std::size_t i = 0; i < N; ++i)
        a[i] = value;
    return a;
}
} // namespace detail

// Decoupled visual geometry style contract (D-18 / D-19, ADR-TWL-06): zero dynamic allocations, ready for external theme injection.
struct ThemeStyle
{
    float cornerRadius = 2.0f;      // rigid 0..2 lpx corners
    float outlineWidth = 1.5f;      // tactile 1.5..2 lpx default outlines
    float focusOutlineWidth = 2.0f; // active/selected rigid accent outline
    float tabAccentHeight = 2.0f;   // FolderTabs top accent bar height (2..3 lpx)
};
static_assert(std::is_trivially_copyable_v<ThemeStyle>);
// A short fixed text (BPM "120.0", position "001:01:01"): set with printf-style formatting, read as a view.
template <std::size_t N> struct FixedText
{
    char text[N]{};
    int length = 0;
    FixedText() = default;
    FixedText(std::string_view s) { set(s); } // NOLINT: implicit from literals in fixtures
    void set(std::string_view s) noexcept
    {
        length = static_cast<int>(s.size() < N - 1 ? s.size() : N - 1);
        for (int i = 0; i < length; ++i)
            text[i] = s[static_cast<std::size_t>(i)];
        text[length] = 0;
    }
    APP_PRINTF_FORMAT(2, 3) void format(const char* fmt, ...) noexcept
    {
        std::va_list args;
        va_start(args, fmt);
        const int n = std::vsnprintf(text, N, fmt, args);
        va_end(args);
        length = n < 0 ? 0 : (n < static_cast<int>(N) ? n : static_cast<int>(N) - 1);
    }
    std::string_view view() const noexcept { return {text, static_cast<std::size_t>(length)}; }
};

struct TrackSummary
{
    std::string_view name{};                     // sample / source name; empty = empty track
    std::string_view typeBadge = "SMPL";         // SMPL / THRU / MIDI / AS-1
    std::string_view stretchBadge = "OFF";       // OFF / RSMPL / M.TMP
    std::string_view loopGlyph = "\xE2\x86\x92"; // → one shot (home.md "Tile status glyphs")
    bool hasContent = false;
    bool muted = false, soloed = false, missing = false;
    bool unsavedTake = false; // plays a recorded take not saved yet: the tile's UNSAVED TAKE badge (sampling.md W3)
    double lastHitMs = -1e9; // trigger flash start (pad hit or meter feed)
    // SET SCALE's selected key (the manual's 1.6: the key last selected by pressing a pad, drawn white): the pitch that
    // pad played, as semitones over the track's PITCH (SAMPLE) or the MIDI note (MIDI / AS-1); kNoKey = none yet.
    static constexpr int kNoKey = -10000;
    int scaleKey = kNoKey;
    float levelDb = -120.0f; // mini level
    float loading = -1.0f;   // 0–1 while the pool loads the track's sample (UI-410), < 0 = not loading
    int activePattern = 1;
    int rackBus = -1;
    int deviceCount = 0;
};

struct RackSummary
{
    FixedText<24> name {};
    int colour = -1;
    int volume = 100;
    int pan = 0;
    int sendA = 0;
    int sendB = 0;
    bool mute = false, solo = false, hasContent = false;
    int assignedTrackCount = 0;
    int deviceCount = 0;
    float levelDb = -120.0f;
    float peakDb = -120.0f;
    float grDb = 0.0f;
};

struct UiState
{
    int selectedTrack = 1; // 1–16, persists across screens (UID-502)
    int scene = 1, pattern = 1;
    bool playing = false, recArmed = false, dirty = false;
    bool shift = false; // SHIFT held: fine steps + FINE captions (UID-161)
    int stepHeld = 0;   // 1–16 while a step key is held (UID-166), 0 = none
    std::uint16_t stepHeldMask = 0; // bit n-1: step key n (1–16) is held
    int shownBar = 0;   // 0–3: the bar the step keys show, toggle and lock on (the BAR keys, SEQUENCE's BAR)
    int stepEntry = 0;  // SEQUENCE's TRIGGER TYPE, what a step key enters: 0 FULL, 1 HALF, 2 PARAM (SEQ-011)
    // BYPASS mode (UI-221): lit by the context bar's BYPASS; while on, a tap or push on a bypassable module toggles
    // its bypass instead of focusing or opening it. Ends with a second BYPASS tap or when the screen changes.
    bool bypassMode = false;
    FixedText<12> bpm{"120.0"}, quantize{"1/16"}, position{"001:01:01"};
    FixedText<20> cpu{};
    bool cpuHigh = false;
    FixedText<96> notice {};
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
    int focusedScene = -1;       // -1 = State 0 Global in SceneView; 0..15 = State 1 focused Scene 1..16
    int previewRack = -1;        // UI-only Global Selector cursor (0..15), zero audio commands; UiSync shows its
                                 // tracks when focusedScene < 0 so turning the knob refreshes TRACKS immediately.
    int patternScope = 0;        // 0 = Global, 1 = Scene, 2 = Track
    int activeDeviceCount = 0;
    bool xyFxActive = false;
    int mixerLayer = 0;          // 0 = Layer 1 Racks 1..16 + Send/Master, 1 = Layer 2 Tracks 1..16
    int sceneLaunchQuantize = 4; // 0..4: Off, Step, Beat, Bar, Pattern
    int deviceMatrixTab = 0;     // 0 = Tracks, 1 = Racks 1-16, 2 = Global Buses, 3 = Outputs (O1)
    int deviceMatrixRack = -1;   // -1 = follow activeScene(), 0..15 = pinned rack in device.matrix
    int deviceMatrixScroll = 0;  // preserved vertical scroll offset across fx.select round-trip
    std::string_view deviceReturnScreen {}; // "device.matrix" or "device.fx" when returning from fx.select
    bool sequenceFollow = false; // PR-D2 D-14: OFF by default (shownBar stays fixed while editing)
    bool developerMode = false;  // PR-D2 D-16: OFF by default (fail-closed on hardware)
    bool dark = true;          // UID-051 / D-19: TORAIZ PRO STUDIO dark-only canonical theme
    bool reduceMotion = false; // UID-066
    // The SCENE | PATTERN context item is greyed (UI-206): set by the body each frame while switching is
    // blocked (SAMPLING/EDIT open, SMP-008; the song plays, ARR-007); the shell clears it on every screen entry.
    bool sceneLocked = false;
    // Pending SCENE BPM confirmation when scene.bpmPolicy == ASK (1) and a scene switch targets a scene with a
    // distinct BPM (SCN-004/SCN-005). Single writer: app/views/FrameArea (commands: scene.bpmPrompt.apply,
    // scene.bpmPrompt.ignore, scene.bpmPrompt.cancel).
    struct SceneBpmPrompt
    {
        bool pending = false;
        std::int8_t scene = -1;   // 0-based target scene (0..15)
        std::int8_t pattern = -1; // 0-based target pattern (0..15)
        float bpm = 0.0f;         // target scene BPM (> 0 when pending)
    };
    SceneBpmPrompt sceneBpmPrompt {};
    // The sampler records / waits (SAMPLING/EDIT, LIVE SAMPLING: UID-777) — the status-row REC shows it too;
    // set by the body each frame (blinking in standby), cleared on every screen entry.
    bool samplerRec = false;
    // The pads' MUTE key, for the status row's MUTE / SOLO badge: Mute = MUTE pad mode (pads toggle mutes), Solo = the
    // MUTE key held (pads toggle solos). Set by the composition root every frame from the pad controller.
    enum class PadMuteView : std::uint8_t { None, Mute, Solo } padMuteView = PadMuteView::None;
    // Which THRU / sampling SOURCE the running devices deliver: the view "audio.inputs" (gui/popups/InputSourcesView.h);
    // a THRU track's `missing` is set by the app from it.

    std::uint16_t effectiveStepHeldMask() const noexcept
    {
        if (stepHeldMask != 0)
            return stepHeldMask;
        if (stepHeld >= 1 && stepHeld <= base::kPads)
            return static_cast<std::uint16_t>(std::uint16_t {1} << (stepHeld - 1));
        return 0;
    }
    // The pattern step (1–64) the held step key locks: its step in the shown bar; 0 = none held.
    int heldPatternStep() const noexcept
    {
        const int s = stepHeld > 0 ? stepHeld : (stepHeldMask != 0 ? std::countr_zero(stepHeldMask) + 1 : 0);
        return s > 0 ? (shownBar & 3) * (base::kStepsPerPattern / 4) + s : 0;
    }
    const TrackSummary& selected() const noexcept { return tracks[static_cast<std::size_t>((selectedTrack - 1) & (base::kTracks - 1))]; }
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
        return (focusedScene >= 0 && focusedScene < base::kScenes ? focusedScene : (scene - 1)) &
               (base::kScenes - 1);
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
