#include "gui/render/OffscreenRenderer.h"

namespace gui::render
{
bool OffscreenRenderer::open(int width, int height, std::string_view atlasDir, std::string& error)
{
    if (! atlas_.loadFrom(atlasDir, CanvasTransform::fit(width, height).scale, error))
        return false;
    renderer_ = makeCpuRenderer(makeSoftRasterizer(atlas_), makeMemoryPresenter(width, height), &atlas_);
    return renderer_ != nullptr;
}

std::function<float(TextStyleId, std::string_view)> OffscreenRenderer::measure() const
{
    return [this](TextStyleId s, std::string_view t) { return atlas_.measure(s, t) / atlas_.scale(); };
}

std::vector<std::uint32_t> OffscreenRenderer::draw(const DrawList& dl, FrameTiming* timing)
{
    std::vector<std::uint32_t> px;
    FrameTiming t;
    if (renderer_ && renderer_->render(dl, t))
        renderer_->readPixels(px);
    if (timing != nullptr)
        *timing = t;
    return px;
}
} // namespace gui::render
