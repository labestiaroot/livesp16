// The screen (plan §12, §13). The GUI renders either into a CPU frame buffer (the soft renderer) or through GLES2;
// the surface presents it. On the desktop the "display" is a window; window events (close, resize, focus) are pumped
// by Platform::pumpEvents() on the UI thread.
#pragma once

#include "base/Result.h"
#include "hal/Gles2.h"

#include <cstdint>
#include <memory>
#include <span>

namespace hal
{
struct Size
{
    int width = 0;
    int height = 0;
    bool operator== (const Size&) const noexcept = default;
};

struct Rect
{
    int x = 0, y = 0, width = 0, height = 0;
    bool empty() const noexcept { return width <= 0 || height <= 0; }
};

enum class PixelFormat : std::uint8_t
{
    Rgb565,   // the unit's frame buffer
    Xrgb8888, // desktop windows, offscreen
};

// A CPU-writable image.
struct FrameBuffer
{
    void* pixels = nullptr;
    int strideBytes = 0;
    Size size;
    PixelFormat format = PixelFormat::Xrgb8888;
};

enum class RenderBackend : std::uint8_t
{
    Soft,  // the GUI writes a FrameBuffer
    Gles2, // the GUI issues GLES2 calls on the render thread with the surface's context current
};

class RenderSurface
{
public:
    virtual ~RenderSurface() = default;
    virtual RenderBackend backend() const noexcept = 0;
    virtual Size size() const noexcept = 0;
    // Soft: the buffer to draw the next frame into (valid until present()).
    virtual FrameBuffer* backBuffer() noexcept { return nullptr; }
    // Gles2: make the context current on the calling (render) thread, and the entry points to draw with.
    virtual bool makeCurrent() noexcept { return false; }
    virtual const Gles2Api* gles() const noexcept { return nullptr; }
    // Shows the frame. `damage` lists the changed areas (empty = everything). Waits for vsync where the platform does.
    virtual void present(std::span<const Rect> damage) = 0;
};

struct DisplayMode
{
    Size size;            // physical pixels (the unit: 800 × 480)
    double refreshHz = 60.0;
    double scale = 1.0;   // desktop: window size / logical 800 × 480
};

class Display
{
public:
    virtual ~Display() = default;
    virtual DisplayMode mode() const noexcept = 0;
    virtual base::Result<std::unique_ptr<RenderSurface>> createSurface(RenderBackend backend) = 0;
    virtual void setBacklight(float /*level01*/) {}
    // Puts the screen back the way the next program expects it (the unit: frame buffer pan to 0,0). [any, also from a
    // crash path: must be async-signal-safe in practice]
    virtual void restore() noexcept {}
};
} // namespace hal
