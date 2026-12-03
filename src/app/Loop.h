// The UI thread's frame loop: platform events, panel events, a frame, the real-time log, termination requests.
// Without a draw hook (no GUI) the frame is a plain fill that shows the loop is alive.
#pragma once

#include "app/StripInput.h"
#include "base/os/Signals.h"
#include "hal/Platform.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

namespace app
{
struct LoopOptions
{
    double runSeconds = 0.0; // 0 = until asked to quit
    double frameHz = 60.0;
    hal::RenderBackend backend = hal::RenderBackend::Soft;
    double idleFrameHz = 0.0;     // 0 = disabled (constant frameHz)
    int idleThresholdFrames = 30; // consecutive idle frames before throttling
};

struct LoopResult
{
    std::uint64_t frames = 0;
    std::uint64_t panelEvents = 0;
    std::uint64_t idleFrames = 0;
    int signal = 0;            // the termination signal that ended it
    bool windowClosed = false; // pumpEvents() returned false
};

class Loop
{
public:
    Loop(hal::Platform& platform, LoopOptions options, base::os::TerminationRequests* termination);
    ~Loop();
    // Runs on the calling (UI) thread.
    LoopResult run();
    // Called on the UI thread once per frame, after the platform's events (the console, later the GUI).
    void setFrameHook(std::function<void()> hook) { frameHook_ = std::move(hook); }
    // The GUI: every control event (panel, keyboard map, the board's touch strip) and touch event in arrival order, then the frame — the draw
    // hook replaces the loop's own "alive" frame (it returns whether it drew).
    void setControlHook(std::function<void(const hal::ControlEvent&)> hook) { controlHook_ = std::move(hook); }
    void setTouchHook(std::function<void(const hal::TouchEvent&)> hook) { touchHook_ = std::move(hook); }
    void setDrawHook(std::function<bool(hal::RenderSurface&)> hook) { drawHook_ = std::move(hook); }
    void setIdlePredicate(std::function<bool()> pred) { idlePredicate_ = std::move(pred); }
    // Asks run() to return after the current frame. [any]
    void quit() noexcept { quit_.store(true, std::memory_order_relaxed); }

private:
    bool drawFrame(std::uint64_t frame);
    void drawGles(std::uint64_t frame);

    hal::Platform& platform_;
    LoopOptions options_;
    base::os::TerminationRequests* termination_;
    std::unique_ptr<hal::RenderSurface> surface_;
    std::function<void()> frameHook_;
    std::function<void(const hal::ControlEvent&)> controlHook_;
    std::function<void(const hal::TouchEvent&)> touchHook_;
    std::function<bool(hal::RenderSurface&)> drawHook_;
    std::function<bool()> idlePredicate_;
    StripInput stripInput_; // the board's touch strip (Platform::strip) as Control::Strip events
    std::atomic<bool> quit_ {false};
};
} // namespace app
