// Freescale/NXP i.MX6 IPUv3 /dev/fb1 (DISP3 FG) hardware overlay driver wrapper.
// Degrades cleanly to available() == false when /dev/fb1 is absent (desktop, X11, or headless).
#pragma once

#include "hal/Display.h"
#include "platform/imx6/io/MxcFbProtocol.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace platform::imx6
{
class Imx6Overlay final
{
public:
    explicit Imx6Overlay(std::string device = "/dev/fb1") noexcept;
    ~Imx6Overlay();
    Imx6Overlay(const Imx6Overlay&) = delete;
    Imx6Overlay& operator= (const Imx6Overlay&) = delete;

    bool open() noexcept;
    void close() noexcept;

    [[nodiscard]] bool available() const noexcept { return fd_ >= 0 && map_ != nullptr && controller_.isOpen(); }
    [[nodiscard]] bool visible() const noexcept { return available() && controller_.isVisible(); }
    [[nodiscard]] hal::Size size() const noexcept { return {controller_.width(), controller_.height()}; }
    [[nodiscard]] int pageCount() const noexcept { return controller_.pageCount(); }
    [[nodiscard]] const std::string& device() const noexcept { return device_; }

    bool setPosition(int x, int y) noexcept;
    bool setGlobalAlpha(int alpha, bool enable) noexcept;
    bool setColorKey(std::uint32_t rgb888, bool enable) noexcept;
    bool show() noexcept;
    bool hide() noexcept;
    bool presentXrgb(const std::uint32_t* xrgb, int w, int h, int stridePixels) noexcept;

private:
    static bool opSetPosition(void* ctx, io::MxcFbPos pos) noexcept;
    static bool opSetColorKey(void* ctx, io::MxcFbColorKey key) noexcept;
    static bool opSetGlobalAlpha(void* ctx, io::MxcFbGblAlpha alpha) noexcept;
    static bool opBlank(void* ctx, int blankMode) noexcept;
    static bool opPanDisplay(void* ctx, std::uint32_t xoffset, std::uint32_t yoffset) noexcept;
    static bool opWaitVsync(void* ctx) noexcept;

    std::string device_;
    int fd_ = -1;
    std::uint16_t* map_ = nullptr;
    std::size_t mapBytes_ = 0;
    alignas(std::uint64_t) std::uint8_t varStorage_[256] {};
    io::OverlayController controller_;
};
} // namespace platform::imx6
