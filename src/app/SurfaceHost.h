// The physical UI in the application (plan §12.3): the surface's input router over the domain's Performer and the GUI
// shell. GuiHost hands it every control event (it decides what reaches the shell) and calls frame() once per UI frame:
// the engine feed for the transport and the scene / pattern, the UTILITY settings it follows (PAD CURVE, PAD VELOCITY,
// PAD MODE SELECT RESPONSE, PRE-COUNT, PAD/BUTTON BRIGHTNESS, MUTE LED BRIGHTNESS), the timed parts, the lamps on the
// platform's panel (≤ 60 Hz) and the status row's REC / MUTE / SOLO state. It drains the engine's event queue: the
// recording events go to the domain's Recorder (one undo step per pass), every other event to `engineEvent` (the one
// consumer of the queue: other areas hook in there).
//
// The shell port maps the surface's Destinations to screen ids and declares which controls a screen takes for itself
// (kCaptures below: the capture masks of plan §12.2, kept here until ScreenSpec carries them). UI thread only.
#pragma once

#include "domain/Performer.h"
#include "domain/Recorder.h"
#include "surface/InputRouter.h"
#include "surface/ShellPort.h"
#include "viewmodel/FeedsView.h"

#include <cstdint>
#include <functional>
#include <memory>

namespace edit
{
class CommandBus;
}
namespace engine
{
struct EngineEvent;
struct UiFeed;
} // namespace engine
namespace gui
{
class Shell;
}
namespace hal
{
class Platform;
}

namespace app
{
class EngineHost;
class SettingsValues;

class SurfaceHost
{
public:
    SurfaceHost(gui::Shell& shell, edit::CommandBus& bus, EngineHost* engine, SettingsValues* settings,
                hal::Platform* platform);
    ~SurfaceHost();

    void control(const hal::ControlEvent& e, double nowMs);
    // After the UI state was filled from the model and the feed (null: no engine). True: an event was handled since the
    // last frame (the screen may show its effect: draw even when the shell saw nothing).
    bool frame(double nowMs, const engine::UiFeed* feed);

    domain::Performer& performer() noexcept { return perf_; }
    surface::InputRouter& router() noexcept { return router_; }
    domain::Recorder& recorder() noexcept { return recorder_; }
    const viewmodel::HardwareSurfaceState& hardwareState() const noexcept { return hardwareState_; }

    // The engine events that are not the recorder's (scene switches, MIDI, overloads …).
    std::function<void(const engine::EngineEvent&)> engineEvent;
    // Invoked when SHIFT + USB STOP is held 1.5 s (returns to boot menu when launched from it).
    std::function<void()> exitToBootmenu;

private:
    class Port;
    void readSettings();
    void paintLamps(double nowMs, const engine::UiFeed* feed);

    gui::Shell& shell_;
    EngineHost* engine_;
    SettingsValues* settings_;
    hal::Platform* platform_;
    domain::Performer perf_;
    domain::Recorder recorder_;
    std::unique_ptr<Port> port_;
    surface::InputRouter router_;
    viewmodel::HardwareSurfaceState hardwareState_{};
    double settingsReadMs_ = -1e12, lampsMs_ = -1e12;
    bool changed_ = true;
    bool hadSurfaceStepHold_ = false;
    std::uint64_t projectGeneration_ = 0;
    std::uint32_t lastMuteLatchCommitSeq_ = 0;
};
} // namespace app
