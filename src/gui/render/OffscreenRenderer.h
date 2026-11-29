// OffscreenRenderer = the `soft` backend + a memory presenter + its own glyph atlas (the offline atlas of the size's
// scale, resources/atlas): renders a DrawList deterministically on any host, for snapshot, contract and benchmark
// tests. Damage tracking is on by default like on the device; setDamageTracking(false) redraws every frame.
#pragma once

#include "gui/render/GlyphAtlas.h"
#include "gui/render/Renderer.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gui::render
{
class OffscreenRenderer
{
public:
    // atlasDir: the folder of the offline atlases (resources/atlas).
    bool open(int width, int height, std::string_view atlasDir, std::string& error);
    Renderer& renderer() noexcept { return *renderer_; }
    const GlyphAtlas& atlas() const noexcept { return atlas_; }
    // Text metrics in canvas lpx (the shell's TextMeasure).
    std::function<float(TextStyleId, std::string_view)> measure() const;
    void setDamageTracking(bool on) { renderer_->setDamageTracking(on); }
    // Renders one frame and returns its pixels (0x00RRGGBB, row-major); empty when the renderer failed.
    std::vector<std::uint32_t> draw(const DrawList&, FrameTiming* timing = nullptr);

private:
    GlyphAtlas atlas_;
    std::unique_ptr<Renderer> renderer_;
};
} // namespace gui::render
