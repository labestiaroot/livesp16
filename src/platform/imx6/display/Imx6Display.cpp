// The unit's screen (see Imx6Display.h).
#include "platform/imx6/display/Imx6Display.h"

#include "base/Log.h"
#include "base/os/DynLib.h"
#include "platform/imx6/io/FbFlip.h"
#include "platform/imx6/io/ScreenMath.h"
#include "platform/shared/Settings.h"
#include "platform/shared/linux/display/EglSurface.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <string_view>
#include <vector>

namespace platform::imx6
{
namespace gl = shared::linux_gl;

namespace
{
constexpr gl::GlDriver kVivanteFb {"vivante-fb", "libGAL-fb.so", "libEGL-fb.so", "libGLESv2-fb.so.2.0.0"};

int readInt(const std::string& path, int fallback)
{
    std::ifstream in(path);
    int v = fallback;
    if (in >> v)
        return v;
    return fallback;
}

bool isAllowedFallbackBacklightPath(std::string_view dir) noexcept
{
    while (! dir.empty() && dir.back() == '/')
        dir.remove_suffix(1);
    // INV-MS-BL: legacy sysfs backlight nodes cause a Kernel Oops (do_DataAbort).
    // Strictly allowlist only pwm-backlight.1 as the guarded ENOENT fallback when /dev/backlight is absent.
    return dir == "/sys/class/backlight/pwm-backlight.1";
}

void writeBacklightLevel(const std::string& backlightDir, int backlightMax, float effectiveLevel)
{
    if (backlightDir == "/dev/backlight")
    {
        constexpr int kSteps[5] = {0x13, 0x2c, 0x5b, 0x9e, 0xf8};
        int val = 0;
        if (effectiveLevel > 0.0f)
        {
            const float clamped = std::isfinite(effectiveLevel) ? std::clamp(effectiveLevel, 0.0f, 1.0f) : 0.0f;
            const int idx = std::clamp(static_cast<int>(std::lround(clamped * 5.0f)) - 1, 0, 4);
            val = kSteps[idx];
        }
        const int fd = ::open("/dev/backlight", O_WRONLY | O_CLOEXEC);
        if (fd < 0)
        {
            APP_LOG_WARN("display", "backlight: cannot open /dev/backlight: %s", std::strerror(errno));
            return;
        }
        struct stat st {};
        if (::fstat(fd, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 156 && minor(st.st_rdev) == 0)
        {
            if (::ioctl(fd, 0x40047000UL, &val) != 0)
                APP_LOG_WARN("display", "backlight: ioctl /dev/backlight failed: %s", std::strerror(errno));
        }
        else
            APP_LOG_WARN("display", "backlight: /dev/backlight major:minor mismatch, refusing ioctl");
        ::close(fd);
        return;
    }
    if (! isAllowedFallbackBacklightPath(backlightDir))
    {
        APP_LOG_WARN("display", "backlight: refusing non-allowlisted sysfs node %s (INV-MS-BL)", backlightDir.c_str());
        return;
    }
    std::ofstream out(backlightDir + "/brightness");
    out << io::backlightValue(effectiveLevel, backlightMax) << '\n';
    if (! out)
        APP_LOG_WARN("display", "backlight: cannot write %s/brightness", backlightDir.c_str());
}

// The -fb flavour's window system: a display per frame buffer, a window on it.
struct FbApi
{
    base::os::DynLib gal, egl; // the -fb flavour, kept loaded (makeEglSurface opens the same libraries again)
    void* (*getDisplayByIndex)(int) = nullptr;
    void (*getDisplayGeometry)(void*, int*, int*) = nullptr;
    void* (*createWindow)(void*, int, int, int, int) = nullptr;
};

FbApi& fbApi()
{
    static FbApi api;
    return api;
}

void varToConfig(const fb_var_screeninfo& var, io::FbScreenConfig& cfg) noexcept
{
    cfg.xres = var.xres;
    cfg.yres = var.yres;
    cfg.xresVirtual = var.xres_virtual;
    cfg.yresVirtual = var.yres_virtual;
    cfg.xoffset = var.xoffset;
    cfg.yoffset = var.yoffset;
    cfg.bitsPerPixel = var.bits_per_pixel;
}

void fixToConfig(const fb_fix_screeninfo& fix, io::FbScreenConfig& cfg) noexcept
{
    cfg.lineLength = fix.line_length;
    cfg.smemLen = fix.smem_len;
}

// The soft surface: the GUI's XRGB8888 back buffer, converted into the mapped RGB565 frame buffer on present().
class FbSoftSurface final : public hal::RenderSurface
{
public:
    FbSoftSurface(int fd, void* map, std::size_t mapBytes, int strideBytes, hal::Size size, int pageCount,
                  const fb_var_screeninfo& var)
        : fd_(fd), map_(static_cast<std::uint16_t*>(map)), mapBytes_(mapBytes), stridePixels_(strideBytes / 2),
          size_(size), var_(var),
          flipper_(pageCount, static_cast<std::uint32_t>(size.height), static_cast<std::uint32_t>(strideBytes / 2)),
          pixels_(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height))
    {
        if (flipper_.pageCount() == 2)
        {
            const std::size_t twoPageBytes =
                (flipper_.pagePixelOffset(1) + static_cast<std::size_t>(size_.height) * static_cast<std::size_t>(stridePixels_)) *
                sizeof(std::uint16_t);
            if (stridePixels_ <= 0 || mapBytes_ < twoPageBytes)
                flipper_.fallbackToSinglePage();
        }
        back_.pixels = pixels_.data();
        back_.strideBytes = size.width * 4;
        back_.size = size;
        back_.format = hal::PixelFormat::Xrgb8888;
    }
    ~FbSoftSurface() override { ::munmap(map_, mapBytes_); }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return size_; }
    hal::FrameBuffer* backBuffer() noexcept override { return &back_; }
    void present(std::span<const hal::Rect> damage) override
    {
        const hal::Rect whole {0, 0, size_.width, size_.height};
        const std::span<const hal::Rect> curRects = damage.empty() ? std::span<const hal::Rect>(&whole, 1) : damage;

        if (flipper_.pageCount() == 2)
        {
            const int back = flipper_.backPage();
            std::uint16_t* const dst = map_ + flipper_.pagePixelOffset(back);
            if (prevFull_ || damage.empty())
            {
                blitRects(dst, std::span<const hal::Rect>(&whole, 1));
            }
            else
            {
                if (! prevDamage_.empty())
                    blitRects(dst, prevDamage_);
                blitRects(dst, curRects);
            }

            var_.xoffset = 0;
            var_.yoffset = flipper_.panYOffset(back);
            if (::ioctl(fd_, FBIOPAN_DISPLAY, &var_) == 0)
            {
                int arg = 0;
                (void) ::ioctl(fd_, FBIO_WAITFORVSYNC, &arg);
                flipper_.advanceFront();
                prevFull_ = damage.empty();
                if (prevFull_)
                    prevDamage_.clear();
                else
                    prevDamage_.assign(damage.begin(), damage.end());
                return;
            }

            // Kernel rejected FBIOPAN_DISPLAY: fall back cleanly to 1-page mode and sync page 0.
            flipper_.fallbackToSinglePage();
            prevFull_ = true;
            prevDamage_.clear();
            int arg = 0;
            (void) ::ioctl(fd_, FBIO_WAITFORVSYNC, &arg);
            blitRects(map_, std::span<const hal::Rect>(&whole, 1));
            return;
        }

        int arg = 0;
        (void) ::ioctl(fd_, FBIO_WAITFORVSYNC, &arg); // best effort: copy right after the vertical blank
        blitRects(map_, curRects);
    }

private:
    void blitRects(std::uint16_t* dst, std::span<const hal::Rect> rects) const noexcept
    {
        for (const auto& r : rects)
        {
            const int x0 = std::clamp(r.x, 0, size_.width), x1 = std::clamp(r.x + r.width, 0, size_.width);
            const int y0 = std::clamp(r.y, 0, size_.height), y1 = std::clamp(r.y + r.height, 0, size_.height);
            for (int y = y0; y < y1; ++y)
                io::toRgb565(pixels_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(size_.width) +
                                 static_cast<std::size_t>(x0),
                             dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(stridePixels_) + x0,
                             x1 - x0);
        }
    }

    int fd_;
    std::uint16_t* map_; // the frame buffer: RGB565, line_length / 2 pixels per row
    std::size_t mapBytes_;
    int stridePixels_;
    hal::Size size_;
    fb_var_screeninfo var_ {};
    io::FbPageFlipper flipper_;
    bool prevFull_ = true;
    std::vector<hal::Rect> prevDamage_;
    std::vector<std::uint32_t> pixels_;
    hal::FrameBuffer back_;
};
} // namespace

Imx6Display::Imx6Display(const hal::PlatformSettings& settings)
    : fbDevice_(shared::setting(settings, "fb_device", "/dev/fb0")),
      overlayDevice_(shared::setting(settings, "overlay_device", "/dev/fb1")),
      backlightDir_(shared::setting(settings, "backlight", "/dev/backlight"))
{
    fb_ = ::open(fbDevice_.c_str(), O_RDWR | O_CLOEXEC);
    const auto which = shared::setting(settings, "display");
    if (which == "x11" || (which.empty() && fb_ < 0 && std::getenv("DISPLAY") != nullptr))
    {
        shared::linux_x11::X11WindowOptions o; // unmanaged: borderless, covering the screen, no cursor
        o.threads = true; // the emulator's shim sends the touches from a thread of its own
        auto w = shared::linux_x11::X11Window::open(o);
        if (w)
        {
            window_ = std::move(w.value());
            size_ = window_->size();
            note_ = "X11 window";
        }
        else
            note_ = "no X11 window: " + w.error().message;
    }
    fb_var_screeninfo var {};
    if (fb_ >= 0 && ::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0 && var.xres > 0 && var.yres > 0)
        size_ = {static_cast<int>(var.xres), static_cast<int>(var.yres)};
    if (backlightDir_ != "none")
    {
        const int blFd = ::open("/dev/backlight", O_WRONLY | O_CLOEXEC);
        if (blFd >= 0)
        {
            struct stat st {};
            if (::fstat(blFd, &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == 156 && minor(st.st_rdev) == 0)
            {
                backlightDir_ = "/dev/backlight";
                backlightMax_ = 0xf8;
            }
            else
                APP_LOG_WARN("display", "backlight: /dev/backlight unexpected device (expected 156:0)");
            ::close(blFd);
        }
        else if (errno == ENOENT)
        {
            const std::string fallback =
                backlightDir_ == "/dev/backlight" ? std::string("/sys/class/backlight/pwm-backlight.1") : backlightDir_;
            if (isAllowedFallbackBacklightPath(fallback))
            {
                backlightDir_ = fallback;
                backlightMax_ = readInt(backlightDir_ + "/max_brightness", 0);
            }
            else
                APP_LOG_WARN("display", "backlight: refusing non-allowlisted sysfs node %s (INV-MS-BL)",
                             fallback.c_str());
        }
        else
            APP_LOG_WARN("display", "backlight: cannot open /dev/backlight: %s", std::strerror(errno));
    }
}

Imx6Display::~Imx6Display()
{
    if (overlay_)
        overlay_->close();
    if (! window_ && fb_ >= 0)
        restore();
    window_.reset();
    if (fb_ >= 0)
    {
        ::close(fb_);
        fb_ = -1;
    }
}

Imx6Overlay* Imx6Display::overlay()
{
    if (! overlay_)
    {
        if (window_)
            overlay_ = std::make_unique<Imx6Overlay>(std::string {});
        else
        {
            overlay_ = std::make_unique<Imx6Overlay>(overlayDevice_);
            (void) overlay_->open();
        }
    }
    return overlay_.get();
}

int Imx6Display::negotiateFbPages() noexcept
{
    if (fb_ < 0)
    {
        pageCount_ = 1;
        return pageCount_;
    }

    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) != 0 || ::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) != 0)
    {
        pageCount_ = 1;
        return pageCount_;
    }
    io::FbScreenConfig cfg {};
    varToConfig(var, cfg);
    fixToConfig(fix, cfg);
    // Never call FBIOPUT_VSCREENINFO: resizing yres_virtual on i.MX6 Linux 3.0.101 reallocates
    // mxc_ipuv3_fb DMA smem_start and permanently detaches boot-time Xfbdev :0 from LCD scanout.
    pageCount_ = static_cast<int>(io::maxSupportedPages(cfg));
    return pageCount_;
}

std::string Imx6Display::describe() const
{
    return (window_ ? std::string("X11") : fbDevice_) + " " + std::to_string(size_.width) + "x" + std::to_string(size_.height) +
           (note_.empty() ? "" : " (" + note_ + ")") + (backlightMax_ > 0 ? ", backlight" : ", no backlight");
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createSurface(hal::RenderBackend backend)
{
    if (window_)
    {
        if (backend == hal::RenderBackend::Gles2)
            return gl::makeEglSurface(*window_, gl::kVivanteX11);
        return shared::linux_x11::makeX11SoftSurface(*window_);
    }
    if (backend == hal::RenderBackend::Gles2)
        return createGles2();
    return createSoft();
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createGles2()
{
    using R = base::Result<std::unique_ptr<hal::RenderSurface>>;
    // Two pages only when /dev/fb0 already has room for two pages; force FB_MULTI_BUFFER=1 otherwise so Vivante
    // libEGL-fb never calls FBIOPUT_VSCREENINFO to grow yres_virtual and reallocate DMA smem_start.
    const int pages = negotiateFbPages();
    if (pages >= 2)
        ::setenv("FB_MULTI_BUFFER", "2", 0);
    else
        ::setenv("FB_MULTI_BUFFER", "1", 1);
    auto& api = fbApi();
    if (! api.egl.loaded())
    {
        auto gal = base::os::DynLib::open(kVivanteFb.gal);
        if (! gal)
            return R::failure("The graphics driver is missing", gal.error().detail);
        api.gal = std::move(gal.value());
        auto egl = base::os::DynLib::open(kVivanteFb.egl);
        if (! egl)
            return R::failure("The graphics driver is missing", egl.error().detail);
        api.egl = std::move(egl.value());
        api.getDisplayByIndex = api.egl.function<void* (*)(int)>("fbGetDisplayByIndex");
        api.getDisplayGeometry = api.egl.function<void (*)(void*, int*, int*)>("fbGetDisplayGeometry");
        api.createWindow = api.egl.function<void* (*)(void*, int, int, int, int)>("fbCreateWindow");
    }
    if (api.getDisplayByIndex == nullptr || api.createWindow == nullptr)
        return R::failure("The graphics driver has no frame buffer windows", kVivanteFb.egl);
    void* display = api.getDisplayByIndex(0);
    int w = size_.width, h = size_.height;
    if (display != nullptr && api.getDisplayGeometry != nullptr)
        api.getDisplayGeometry(display, &w, &h);
    void* window = display != nullptr ? api.createWindow(display, 0, 0, w, h) : nullptr;
    if (window == nullptr)
        return R::failure("Cannot open the frame buffer for GLES2", fbDevice_);
    gl::EglTarget target;
    target.nativeDisplay = display;
    target.nativeWindow = reinterpret_cast<std::uintptr_t>(window);
    const hal::Size size {w, h};
    target.size = [size] { return size; };
    target.rgb565 = true;
    auto s = gl::makeEglSurface(target, kVivanteFb);
    if (s)
        note_ = std::string("GLES2 ") + kVivanteFb.flavour + (pages == 2 ? ", 2 pages" : ", 1 page");
    return s;
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createSoft()
{
    using R = base::Result<std::unique_ptr<hal::RenderSurface>>;
    if (fb_ < 0)
        return R::failure("No frame buffer", fbDevice_);
    const int pages = negotiateFbPages();
    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) != 0 || ::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) != 0)
        return R::failure("Cannot read the frame buffer's mode", fbDevice_);
    if (var.bits_per_pixel != 16)
        return R::failure("The frame buffer is not RGB565", std::to_string(var.bits_per_pixel) + " bits per pixel");
    if (size_.width <= 0 || size_.height <= 0 || fix.smem_len == 0 || fix.line_length == 0)
        return R::failure("The frame buffer has empty geometry", fbDevice_);
    const std::uint64_t minLineBytes = static_cast<std::uint64_t>(size_.width) * 2u;
    const std::uint64_t lineBytes = static_cast<std::uint64_t>(fix.line_length);
    const std::uint64_t minSmemBytes = static_cast<std::uint64_t>(size_.height) * lineBytes;
    if (lineBytes < minLineBytes || lineBytes > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
        static_cast<std::uint64_t>(fix.smem_len) < minSmemBytes)
        return R::failure("The frame buffer geometry is too small", fbDevice_);
    void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_, 0);
    if (map == MAP_FAILED)
        return R::failure("Cannot map the frame buffer", fbDevice_);
    std::memset(map, 0, fix.smem_len);
    var.xoffset = 0;
    var.yoffset = 0;
    (void) ::ioctl(fb_, FBIOPAN_DISPLAY, &var);
    int vsyncArg = 0;
    (void) ::ioctl(fb_, FBIO_WAITFORVSYNC, &vsyncArg);
    note_ = pages == 2 ? "soft RGB565, 2 pages" : "soft RGB565, 1 page";
    return std::unique_ptr<hal::RenderSurface>(std::make_unique<FbSoftSurface>(
        fb_, map, fix.smem_len, static_cast<int>(fix.line_length), size_, pages, var));
}

void Imx6Display::setBacklight(float level01)
{
    if (! std::isfinite(level01))
        return;
    level_ = std::clamp(level01, 0.0f, 1.0f);
    if (backlightMax_ <= 0 || dimmed_)
        return;
    writeBacklightLevel(backlightDir_, backlightMax_, level_);
}

void Imx6Display::setDimmed(bool on)
{
    constexpr float kDimLevel = 0.1f;
    if (backlightMax_ <= 0)
        return;
    dimmed_ = on;
    writeBacklightLevel(backlightDir_, backlightMax_, on ? kDimLevel * level_ : level_);
}

void Imx6Display::restore() noexcept
{
    if (overlay_)
        overlay_->close();
    if (fb_ < 0 || window_)
        return;
    fb_fix_screeninfo fix {};
    if (::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) == 0 && fix.smem_len > 0)
    {
        void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_, 0);
        if (map != MAP_FAILED)
        {
            std::memset(map, 0, fix.smem_len);
            ::munmap(map, fix.smem_len);
        }
    }
    fb_var_screeninfo var {};
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0)
    {
        var.xoffset = 0;
        var.yoffset = 0;
        (void) ::ioctl(fb_, FBIOPAN_DISPLAY, &var);
    }
    pageCount_ = 1;
    int vsyncArg = 0;
    (void) ::ioctl(fb_, FBIO_WAITFORVSYNC, &vsyncArg);
}
} // namespace platform::imx6
