// What the physical UI needs of the touch-screen shell (plan §12.3): the surface may not include gui/, so the app
// implements this port over gui::Shell (app/SurfaceHost). The surface names screens by Destination, never by a screen
// id, and asks the current screen's capture mask instead of comparing screen ids (plan §2 rule 3).
#pragma once

#include "hal/Controls.h"

#include <cstdint>
#include <string_view>

namespace surface
{
// The screens a key chord opens (KeyChords.h). The app maps each to its screen (SET SCALE: the selected track's —
// SET SCALE (MIDI) on MIDI / AS-1 tracks — with its breadcrumb parent first, so BACK returns there).
enum class Destination : std::uint8_t
{
    SceneManager, // SHIFT + SCENE
    SetScale,     // SHIFT + lit SCALE
    SetSlice,     // SHIFT + lit SLICE
    LiveSampling, // SHIFT + TRACK
};

// Controls the current screen takes for itself (its body handles them; the surface leaves them alone).
enum Capture : std::uint32_t
{
    kCaptureNone = 0,
    kCapturePads = 1u << 0,  // pads: the screen's (SAMPLING/EDIT, SCENE MANAGER's pad tab)
    kCaptureSteps = 1u << 1, // step keys: the screen's step editor (SEQUENCE)
    kCaptureBars = 1u << 2,  // BAR keys (SEQUENCE)
    kCaptureRec = 1u << 3,   // REC: the sampler's (SAMPLING/EDIT, LIVE SAMPLING)
    kSharePads = 1u << 4,    // the screen sees the pads too; the surface still plays them (SCENE MANAGER's track tab)
};

class ShellPort
{
public:
    virtual ~ShellPort() = default;

    // The event goes on to the shell (navigation, encoders, the screen's body).
    virtual void forward(const hal::ControlEvent& e, double nowMs) = 0;
    // The one selected track (TRK-041), 0-based; the shell's UI state holds it.
    virtual int selectedTrack() const = 0;
    virtual void selectTrack(int track0) = 0;
    // The bar the step keys show, 0–3; the shell's UI state holds it (the BAR keys and SEQUENCE's BAR set it), so a
    // step key toggles and a held step key locks the same step.
    virtual int shownBar() const = 0;
    virtual void showBar(int bar0) = 0;
    virtual int stepEntry() const { return 0; } // SEQUENCE's TRIGGER TYPE: 0 FULL, 1 HALF, 2 PARAM
    // A pad hit for the screen's track tiles (HOME's flash).
    virtual void trackHit(int /*track0*/, double /*nowMs*/) {}
    virtual bool showing(Destination) const = 0;
    virtual void open(Destination) = 0;
    virtual void back() = 0;
    // The current screen's Capture bits.
    virtual std::uint32_t captures() const { return kCaptureNone; }
    // The coarse steps of the column encoder `knob0` turns (its span for the acceleration cap; 0 = never accelerate:
    // enums, ON/OFF, nothing bound).
    virtual long long knobSteps(int /*knob0*/) const { return 0; }
    // True when turning `knobIndex0To5` (0–5) while a step is held can write a parameter lock.
    virtual bool knobLockable(int knobIndex0To5) const
    {
        (void)knobIndex0To5;
        return true;
    }
    // USB STOP held: safely eject the removable media (BM; needs the platform's safeEject capability).
    virtual void safeEject() {}
    // SHIFT + USB STOP held 1.5 s: save and return to the boot menu.
    virtual void exitToBootmenu() {}

    // v4.4 Two-Layer & 3-Modifier navigation/state
    virtual int focusedScene() const { return -1; }
    virtual void focusScene(int /*scene0*/) {}
    virtual bool inSceneView() const { return false; }
    virtual bool inTrackView() const { return false; }
    virtual bool inMixer() const { return false; }
    virtual bool inGlobalMixerLayer() const { return inMixer(); }
    virtual bool inDeviceMatrixRackLayer() const { return false; }
    virtual void openSceneView() {}
    virtual void openSceneInMixerOrSceneView(int /*scene0*/) {}
    virtual void openTrackView(int /*scene0*/, int /*track0*/) {}
    virtual void openSequenceForScene(int /*scene0*/) {}
    virtual void openPatternEditorForTrack(int /*scene0*/, int /*track0*/) {}
    virtual void openTrackPattern(int /*scene0*/, int /*track0*/, int /*pattern0*/) {}
    virtual void toggleContextualPatternEditor() {}
    virtual int patternScope() const { return 0; }
    virtual void cyclePatternScope() {}
    virtual void openMixerOrToggleLayer() {}
    virtual void openUtility() {}
    virtual void showToast(std::string_view /*text*/) {}
};

inline int editScene(const ShellPort& shell, int fallbackScene) noexcept
{
    // PR-B editScene contract: the 0-based scene that track edits, pad queries, step keys and lamps inspect.
    // Returns focusedScene when >= 0 (State 1: 1:1 on the focused Rack's tracks), else fallbackScene (usually the
    // playing/current scene). Global View (focused < 0) must NOT use editScene for sounding pads; pads address
    // explicit Rack = pad via Performer::padPressForRack, and lamps paintScenePads(-1). Never mutates state.
    const int f = shell.focusedScene();
    return f >= 0 ? f : fallbackScene;
}

// PR-SSOT-RACK (SSOT-08) canonical Global Rack View predicate: focused < 0 AND an actual Global surface — the Home
// scene grid, the Mixer's Global Racks layer, or Device Matrix's Rack/Outputs tabs. Every rack/scene pad paint and
// open decision (LampModel's paintScenePads, InputRouter's TRACK-held open) resolves through this ONE predicate so LCD
// and pads never disagree on what Global is. A bare focusedScene < 0 outside it (the default shell, a popup, a track
// screen, Mixer Tracks layer, Device Matrix Tracks tab) is the PR-B Rack = pad action contract above, never Global
// Rack View: those surfaces keep track/slice lamps on the edit scene.
inline bool isGlobalRackView(const ShellPort& s) noexcept
{
    return s.focusedScene() < 0 && (s.inSceneView() || s.inGlobalMixerLayer() || s.inDeviceMatrixRackLayer());
}
} // namespace surface
