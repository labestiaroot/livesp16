// The unit's screen (plan §12, §13.1): the 800 × 480 LCD on /dev/fb0 (RGB565). GLES2 through the Vivante GC2000's
// -fb driver flavour (fbGetDisplayByIndex / fbCreateWindow, FB_MULTI_BUFFER=2 only when /dev/fb0 already has two pages
// pre-allocated, else forced to 1 so neither we nor libEGL-fb ever call FBIOPUT_VSCREENINFO and reallocate DMA
// smem_start out from under boot-time Xfbdev :0), else the soft renderer: the GUI draws an XRGB8888 back buffer,
// present() converts the damaged areas into the frame buffer. restore() clears and pans /dev/fb0 back to 0,0 for the
// stock application without calling FBIOPUT_VSCREENINFO. The backlight is /dev/backlight (156:0) or pwm-backlight.1.
//
// Under an X server (the stock image's, as v1 ran, or the emulator's display) the screen is an override-redirect window
// covering the X screen instead: the soft surface through the shared X11 surface, GLES2 through the Vivante -x11
// flavour.
//
// Settings: display=fb | x11 (default: fb, x11 when there is no frame buffer and DISPLAY is set), fb_device=/dev/fb0,
// backlight=<device or sysfs dir> (default /dev/backlight, fallback /sys/class/backlight/pwm-backlight.1, "none" =
// off).
#pragma once

#include "hal/Display.h"
#include "hal/Platform.h"
#include "platform/imx6/display/Imx6Overlay.h"
#include "platform/shared/linux/display/X11Window.h"

#include <cstdint>
#include <memory>
#include <string>

namespace platform::imx6
{
class Imx6Display final : public hal::Display
{
public:
    explicit Imx6Display(const hal::PlatformSettings& settings);
    ~Imx6Display() override;
    Imx6Display(const Imx6Display&) = delete;
    Imx6Display& operator= (const Imx6Display&) = delete;

    hal::DisplayMode mode() const noexcept override { return {size_, 60.0, 1.0}; }
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend backend) override;
    void setBacklight(float level01) override; // LCD BRIGHTNESS (kept while dimmed, applied on wake)
    // AUTO STANDBY's dimmed screen: a tenth of the brightness, back to it when off.
    void setDimmed(bool on);
    void restore() noexcept override;

    bool hasBacklight() const noexcept { return backlightMax_ > 0; }
    bool onX11() const noexcept { return window_ != nullptr; }
    Imx6Overlay* overlay();
    // Under an X server: the window's next pointer event as a touch (see X11Window::nextPointer). [ui]
    bool nextPointer(hal::TouchEvent& out) noexcept { return window_ && window_->nextPointer(out); }
    std::string describe() const;

private:
    base::Result<std::unique_ptr<hal::RenderSurface>> createGles2();
    base::Result<std::unique_ptr<hal::RenderSurface>> createSoft();
    int negotiateFbPages() noexcept;

    std::string fbDevice_, overlayDevice_, backlightDir_, note_;
    std::unique_ptr<shared::linux_x11::X11Window> window_; // display=x11
    std::unique_ptr<Imx6Overlay> overlay_;
    int fb_ = -1; // kept open for restore()
    hal::Size size_ {800, 480};
    int pageCount_ = 1;
    int backlightMax_ = 0;
    float level_ = 1.0f;
    bool dimmed_ = false;
};
} // namespace platform::imx6
