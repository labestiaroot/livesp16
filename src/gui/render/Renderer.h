// Renderer backends: GLES2 (on the unit's framebuffer, on X11 / Wayland) and software (the custom rasteriser).
//
// A backend draws a DrawList (canvas lpx) to its surface, scaled uniformly to fit (UID-101), and presents it. The
// platform picks the backend (hal::Display); the app falls back to soft when a GL backend cannot start.
//
// Damage (gui/render/Damage.h): every backend skips frames in which nothing changed (a vsynced backend then still paces
// to 60 Hz); soft redraws only what changed (clipping and a partial present), GLES2 redraws a changed frame in full
// (hal::RenderSurface reports no buffer age; gui/render/GlesRenderer.h). setDamageTracking(false) redraws every frame.
#pragma once

#include "gui/render/Damage.h"
#include "gui/render/DrawList.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gui
{
class GlyphAtlas;

struct FrameTiming
{
    double rasterMs = 0;     // CPU time to turn the DrawList into pixels or GL commands
    double presentMs = 0;    // swap / XPutImage until the frame is handed over
    long damagedPixels = -1; // surface pixels redrawn this frame (0 = nothing changed, -1 = backend does not say)
};

// Canvas (1280 x 768 lpx) -> surface pixels: uniform scale, centred, letterbox filled by the caller's bg.
struct CanvasTransform
{
    float scale = 1, offsetX = 0, offsetY = 0;
    static CanvasTransform fit(int surfaceW, int surfaceH, int canvasW = 1280, int canvasH = 768) noexcept
    {
        const float s = std::min(static_cast<float>(surfaceW) / canvasW, static_cast<float>(surfaceH) / canvasH);
        return {s, (surfaceW - canvasW * s) * 0.5f, (surfaceH - canvasH * s) * 0.5f};
    }
};

class Renderer
{
public:
    virtual ~Renderer() = default;
    virtual std::string_view name() const noexcept = 0;
    virtual int width() const noexcept = 0;
    virtual int height() const noexcept = 0;
    // Draws and presents one frame. False when the surface is lost (the app then falls back to the next backend).
    virtual bool render(const DrawList& list, FrameTiming& timing) = 0;
    // The last frame as 0x00RRGGBB pixels, row-major, width() x height() (snapshot tests, screenshots).
    virtual bool readPixels(std::vector<std::uint32_t>& out) = 0;
    // One line for the log: driver, surface, pixel format.
    virtual std::string describe() const = 0;
    // Damage tracking on (default) or off (every frame redrawn in full: comparisons, benchmarks).
    virtual void setDamageTracking(bool on) { (void)on; }
    // The next frame is redrawn in full (surface contents lost, e.g. an expose).
    virtual void invalidate() {}
};

// CPU side of the software backends: turn a DrawList into 0x00RRGGBB pixels.
class CpuRasterizer
{
public:
    virtual ~CpuRasterizer() = default;
    virtual std::string_view name() const noexcept = 0;
    virtual void draw(const DrawList& list, std::uint32_t* pixels, int width, int height, int stridePixels) = 0;
    // Redraws only `clip` (surface pixels): every pixel inside it ends exactly as a full draw() would leave it, pixels
    // outside are not touched. The default draws everything (correct, not cheap).
    virtual void drawClipped(const DrawList& list, std::uint32_t* pixels, int width, int height, int stridePixels,
                             const IRect& clip)
    {
        (void)clip;
        draw(list, pixels, width, height, stridePixels);
    }
};

// Where software backends' pixels go: an offscreen buffer (tests, host snapshots) or a window (platform).
class PixelPresenter
{
public:
    virtual ~PixelPresenter() = default;
    virtual int width() const noexcept = 0;
    virtual int height() const noexcept = 0;
    virtual std::uint32_t* pixels() noexcept = 0;
    virtual int stridePixels() const noexcept = 0;
    virtual bool present() = 0;
    // Hands over only `rects` (the rest of the surface is unchanged since the previous present). Default: present().
    virtual bool presentRects(std::span<const IRect> rects)
    {
        (void)rects;
        return present();
    }
    virtual std::string describe() const = 0;
};

std::unique_ptr<CpuRasterizer> makeSoftRasterizer(const GlyphAtlas& atlas);
std::unique_ptr<PixelPresenter> makeMemoryPresenter(int width, int height);
// `atlas` (optional) measures text for tight damage bounds; without it changed text damages its whole row band.
std::unique_ptr<Renderer> makeCpuRenderer(std::unique_ptr<CpuRasterizer>, std::unique_ptr<PixelPresenter>,
                                          const GlyphAtlas* atlas = nullptr);
} // namespace gui
