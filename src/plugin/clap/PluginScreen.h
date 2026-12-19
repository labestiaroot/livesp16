// The host side of org.sixteen.screen/2 (plan §10.2): a canvas the plug-in paints into on the main thread, rendered
// only when the plug-in asked (request_redraw, from any thread), an input it consumed changed something, or the
// canvas is new; at most every kMinFrameMs, every kLoadedFrameMs while the audio load is high. Each render's dirty
// rectangles are clamped to the canvas (a bad or overflowing list becomes the whole canvas), so the GUI uploads and
// blits only those. Plug-ins without the extension get the host's parameter page instead (gui, not here).
//
// org.sixteen.screen/1 (PR #16's version, ScreenExt.h) through the same calls, for a plug-in without a usable /2: the
// canvas is its fixed 780 x 285; it has no request_redraw, so every frame is due, at the same kMinFrameMs /
// kLoadedFrameMs cadence; a render that reports a change (or a full one) is one dirty rectangle of the whole canvas.
// Around each input the parameter values the plug-in changed itself are taken into the instance (PR #16's before /
// after reading: Instance::adoptPluginValues). Its knob bank is read by RemoteControls.
#pragma once

#include "plugin/clap/Instance.h"
#include "plugin/clap/ScreenExt.h"

#include <cstdint>
#include <span>
#include <vector>

namespace plugin::clap
{
class PluginScreen
{
public:
    static constexpr std::uint32_t kMinFrameMs = 33;
    static constexpr std::uint32_t kLoadedFrameMs = 100;
    static constexpr std::uint16_t kMinSide = 32;

    explicit PluginScreen(Instance& instance);
    ~PluginScreen(); // closes

    // The plug-in has a usable org.sixteen.screen/2 (struct size and version checked) or /1.
    bool available() const noexcept { return ext_ != nullptr || v1_ != nullptr; }
    int version() const noexcept { return ext_ != nullptr ? 2 : v1_ != nullptr ? 1 : 0; } // the one hosted (0 = none)

    // Opens the canvas: the plug-in's preferred size clamped to [kMinSide, max] (/1: its fixed 780 x 285, false when
    // that is larger than max). False without the extension.
    bool open(std::uint16_t maxWidth = SIXTEEN_SCREEN_DEFAULT_WIDTH,
              std::uint16_t maxHeight = SIXTEEN_SCREEN_DEFAULT_HEIGHT);
    void close();
    bool isOpen() const noexcept { return open_; }

    // The UI frame: renders when due. The dirty rectangles of this frame (empty = nothing changed).
    std::span<const sixteen_screen_rect_t> frame(std::uint32_t nowMs, bool audioLoadHigh = false);
    void invalidate() noexcept { full_ = true; } // the next frame repaints everything (lost surface)

    bool touch(std::int32_t phase, std::int32_t x, std::int32_t y);
    bool selectorTurn(std::int32_t delta);
    bool selectorPush();

    const std::uint32_t* pixels() const noexcept { return pixels_.data(); }
    std::uint16_t width() const noexcept { return surface_.width; }
    std::uint16_t height() const noexcept { return surface_.height; }
    std::uint16_t stride() const noexcept { return surface_.stride; }
    std::uint64_t serial() const noexcept { return serial_; }   // bumps when a render changed pixels
    std::uint64_t renders() const noexcept { return renders_; } // render calls

private:
    std::span<const sixteen_screen_rect_t> frameV1(std::uint32_t nowMs, bool audioLoadHigh);
    template <typename Fn> bool inputV1(Fn&& call);
    void syncExtensions();

    Instance& inst_;
    const sixteen_plugin_screen_t* ext_ = nullptr;
    const sixteen_plugin_screen_v1_t* v1_ = nullptr;
    std::uint32_t lastRestarts_ = 0;
    std::vector<std::uint32_t> pixels_;
    sixteen_screen_surface_t surface_ {};
    sixteen_screen_surface_v1_t surfaceV1_ = {};
    std::vector<double> before_; // /1: the plug-in's values before an input
    std::vector<sixteen_screen_rect_t> dirty_;
    bool open_ = false, full_ = true, pending_ = true;
    std::uint32_t lastRenderMs_ = 0;
    bool rendered_ = false;
    std::uint64_t serial_ = 0, renders_ = 0;
};
} // namespace plugin::clap
