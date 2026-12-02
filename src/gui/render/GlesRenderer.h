// The GLES2 backend (plan §12; v1 ui/render/gles/GlesRenderer.cpp ported onto hal::RenderSurface): the platform owns
// the display, the EGL surface and the driver (one flavour per process, platform/shared/linux/display/EglSurface); this
// file only draws, through the surface's hal::Gles2Api table — no GL header or library above the platform.
//
// Drawing: the whole DrawList becomes one vertex array and one glDrawArrays per frame (one more per image). Rounded
// rectangles and their outlines are quads whose fragment shader evaluates a rounded-box signed distance (anti-aliased,
// any radius); glyphs are quads sampling the 8-bit atlas (an ALPHA texture); an image (DrawCmd::Op::Image) is a quad
// sampling an RGBA texture of its own (nearest, as the soft path), uploaded when its serial changes — only its dirty
// rectangles when the texture holds the serial before. Client-side vertex arrays, no per-frame allocation after the
// first frames.
//
// Scale: the canvas (1280 × 768 lpx) is drawn at the atlas's scale, centred in the surface; the letterbox takes the
// canvas background (the first full-canvas fill). Glyphs are rasterised offline at that scale, so text stays exact.
//
// Damage: a frame in which nothing changed is neither drawn nor presented (gui/render/Damage.h). A changed frame is
// redrawn in full: the surface does not report the back buffer's age, so partial redraws are not safe.
//
// Render thread = the UI thread, with the surface's context current (makeCurrent at creation and before each frame).
#pragma once

#include "gui/render/Renderer.h"

#include <memory>
#include <string>

namespace hal
{
class RenderSurface;
}

namespace gui
{
class GlyphAtlas;

// Null (and `error` set) when the surface is not a GLES2 one or the GL set-up fails; the caller falls back to soft.
std::unique_ptr<Renderer> makeGlesRenderer(hal::RenderSurface& surface, const GlyphAtlas& atlas, std::string& error);
} // namespace gui
