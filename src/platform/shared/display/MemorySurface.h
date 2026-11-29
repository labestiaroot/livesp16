// A soft render surface in plain memory (headless, tests, and the frame the X11 presenter copies from when it cannot
// draw in place). present() only counts frames and remembers the damage; an observer can look at the pixels.
#pragma once

#include "hal/Display.h"

#include <cstdint>
#include <vector>

namespace platform::shared
{
class MemorySurface final : public hal::RenderSurface
{
public:
    explicit MemorySurface(hal::Size size)
        : pixels_(static_cast<std::size_t>(size.width * size.height), 0u)
    {
        fb_.pixels = pixels_.data();
        fb_.strideBytes = size.width * 4;
        fb_.size = size;
        fb_.format = hal::PixelFormat::Xrgb8888;
    }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return fb_.size; }
    hal::FrameBuffer* backBuffer() noexcept override { return &fb_; }
    void present(std::span<const hal::Rect> damage) override
    {
        ++frames_;
        lastDamage_.assign(damage.begin(), damage.end());
    }

    std::uint64_t frames() const noexcept { return frames_; }
    const std::vector<hal::Rect>& lastDamage() const noexcept { return lastDamage_; }
    std::uint32_t pixel(int x, int y) const noexcept
    {
        return pixels_[static_cast<std::size_t>(y * fb_.size.width + x)];
    }

private:
    std::vector<std::uint32_t> pixels_;
    hal::FrameBuffer fb_;
    std::uint64_t frames_ = 0;
    std::vector<hal::Rect> lastDamage_;
};

// A display that is only memory (the headless platform's "offscreen").
class MemoryDisplay final : public hal::Display
{
public:
    explicit MemoryDisplay(hal::Size size = {800, 480}) : size_(size) {}
    hal::DisplayMode mode() const noexcept override { return {size_, 60.0, 1.0}; }
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend backend) override
    {
        if (backend != hal::RenderBackend::Soft)
            return base::Result<std::unique_ptr<hal::RenderSurface>>::failure("Offscreen rendering is software only");
        return std::unique_ptr<hal::RenderSurface>(std::make_unique<MemorySurface>(size_));
    }

private:
    hal::Size size_;
};
} // namespace platform::shared
